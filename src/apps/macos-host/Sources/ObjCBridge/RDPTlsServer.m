#import "RDPTlsServer.h"
#import <Security/Security.h>
#import <Security/SecureTransport.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include "rdp_server_c.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static uint64_t nowMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static OSStatus sslReadFunc(SSLConnectionRef connection, void *data, size_t *dataLength) {
    int fd = (int)(intptr_t)connection;
    size_t want = *dataLength, got = 0;
    uint8_t *dst = (uint8_t *)data;
    while (got < want) {
        ssize_t n = recv(fd, dst + got, want - got, 0);
        if (n > 0) got += (size_t)n;
        else if (n == 0) { *dataLength = got; return errSSLClosedGraceful; }
        else if (errno == EINTR) continue;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) { *dataLength = got; return errSSLWouldBlock; }
        else { *dataLength = got; return errSSLClosedAbort; }
    }
    *dataLength = got;
    return noErr;
}

static OSStatus sslWriteFunc(SSLConnectionRef connection, const void *data, size_t *dataLength) {
    int fd = (int)(intptr_t)connection;
    size_t want = *dataLength, sent = 0;
    const uint8_t *src = (const uint8_t *)data;
    while (sent < want) {
        ssize_t n = send(fd, src + sent, want - sent, 0);
        if (n > 0) sent += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { *dataLength = sent; return errSSLWouldBlock; }
        else { *dataLength = sent; return errSSLClosedAbort; }
    }
    *dataLength = sent;
    return noErr;
}

static int rawReadExact(int fd, uint8_t *dst, size_t len, _Atomic BOOL *closed) {
    size_t got = 0;
    uint64_t deadline = nowMs() + 15000;
    while (got < len && !atomic_load(closed)) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, 50);
        if (pr == 0) {
            if (nowMs() > deadline) return 0;
            continue;
        }
        if (pr < 0) { if (errno == EINTR) continue; return 0; }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
        ssize_t n = recv(fd, dst + got, len - got, 0);
        if (n > 0) got += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return 0;
    }
    return got >= len ? 1 : 0;
}

static int rawWriteAll(int fd, const uint8_t *src, size_t len, _Atomic BOOL *closed) {
    size_t sent = 0;
    uint64_t deadline = nowMs() + 3000;
    while (sent < len && !atomic_load(closed)) {
        ssize_t n = send(fd, src + sent, len - sent, 0);
        if (n > 0) { sent += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (nowMs() > deadline) return 0;
            struct pollfd pfd = { fd, POLLOUT, 0 };
            poll(&pfd, 1, 20);
            continue;
        }
        return 0;
    }
    return sent >= len ? 1 : 0;
}

/// ARC-managed per-client session wrapper: keeps C++ RdpSession and SSLContext alive
/// until both the reader loop and any in-flight video/audio pushes complete, with zero lock held during I/O.
@interface RDPClientSession : NSObject {
@public
    int _fd;
    SSLContextRef _ssl;
    BOOL _useTls;
    _Atomic BOOL _closed;
    pthread_mutex_t _sslLock;
    __weak RDPTlsServer *_server;
    LrdpRdpSessionHandle *_handle;
}
- (instancetype)initWithFd:(int)fd server:(RDPTlsServer *)server;
- (void)closeTransport;
- (void)cleanupSslAndFd;
@end

@implementation RDPClientSession

- (instancetype)initWithFd:(int)fd server:(RDPTlsServer *)server {
    self = [super init];
    if (self) {
        _fd = fd;
        _ssl = NULL;
        _useTls = NO;
        atomic_init(&_closed, NO);
        pthread_mutex_init(&_sslLock, NULL);
        _server = server;
        _handle = NULL;
    }
    return self;
}

- (void)closeTransport {
    atomic_store(&_closed, YES);
    if (_fd >= 0) shutdown(_fd, SHUT_RDWR);
    if (_handle) lrdp_rdp_session_stop(_handle);
}

- (void)cleanupSslAndFd {
    atomic_store(&_closed, YES);
    pthread_mutex_lock(&_sslLock);
    if (_ssl) {
        SSLClose(_ssl);
        CFRelease(_ssl);
        _ssl = NULL;
    }
    if (_fd >= 0) {
        shutdown(_fd, SHUT_RDWR);
        close(_fd);
        _fd = -1;
    }
    pthread_mutex_unlock(&_sslLock);
}

- (void)dealloc {
    [self cleanupSslAndFd];
    if (_handle) {
        lrdp_rdp_session_destroy(_handle);
        _handle = NULL;
    }
    pthread_mutex_destroy(&_sslLock);
}

@end

@implementation RDPTlsServer {
    uint16_t _port;
    NSString *_username;
    NSString *_password;
    NSString *_codecPreference;
    uint8_t _quant;
    uint32_t _maxInFlightFrames;
    BOOL _hideClientCursor;
    NSString *_p12Path;
    NSString *_p12Password;
    CFArrayRef _certs;
    NSData *_certDerData;
    int _listenFd;
    BOOL _stopped;
    NSLock *_lock;
    RDPClientSession *_activeSession;
}

- (instancetype)initWithPort:(uint16_t)port
                    username:(NSString *)username
                    password:(NSString *)password
             codecPreference:(NSString *)codecPreference
                       quant:(uint8_t)quant
           maxInFlightFrames:(uint32_t)maxInFlightFrames
            hideClientCursor:(BOOL)hideClientCursor
                     p12Path:(NSString *)p12Path
                 p12Password:(NSString *)p12Password {
    self = [super init];
    if (self) {
        _port = port;
        _username = [username copy];
        _password = [password copy];
        _codecPreference = [codecPreference copy];
        _quant = quant;
        _maxInFlightFrames = maxInFlightFrames;
        _hideClientCursor = hideClientCursor;
        _p12Path = [p12Path copy];
        _p12Password = [p12Password copy];
        _listenFd = -1;
        _lock = [[NSLock alloc] init];
    }
    return self;
}

- (void)dealloc {
    [self stop];
    if (_certs) { CFRelease(_certs); _certs = NULL; }
}

- (RDPClientSession *)currentActiveSession {
    [_lock lock];
    RDPClientSession *s = _activeSession;
    [_lock unlock];
    return s;
}

- (BOOL)hasActiveClient {
    RDPClientSession *s = [self currentActiveSession];
    return (s != nil && s->_handle != NULL && lrdp_rdp_session_is_ready(s->_handle) != 0);
}

- (BOOL)isAudioReady {
    RDPClientSession *s = [self currentActiveSession];
    return (s != nil && s->_handle != NULL && lrdp_rdp_session_is_audio_ready(s->_handle) != 0);
}

- (int)negotiatedCodec {
    RDPClientSession *s = [self currentActiveSession];
    return (s != nil && s->_handle != NULL) ? lrdp_rdp_session_negotiated_codec(s->_handle) : LRDP_RDP_CODEC_H264;
}

- (BOOL)loadCertificate {
    NSString *kcPath = [[NSHomeDirectory() stringByAppendingPathComponent:@"code/local-rdp/build/rdp-tls.keychain-db"] copy];
    SecKeychainRef kc = NULL;
    if (SecKeychainOpen(kcPath.UTF8String, &kc) == errSecSuccess && kc) {
        SecKeychainUnlock(kc, (UInt32)_p12Password.length, _p12Password.UTF8String, true);
        NSDictionary *query = @{
            (__bridge id)kSecClass : (__bridge id)kSecClassIdentity,
            (__bridge id)kSecMatchSearchList : @[ (__bridge id)kc ],
            (__bridge id)kSecReturnRef : @YES,
            (__bridge id)kSecMatchLimit : (__bridge id)kSecMatchLimitOne
        };
        CFTypeRef item = NULL;
        OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)query, &item);
        CFRelease(kc);
        if (st == errSecSuccess && item) {
            SecIdentityRef identity = (SecIdentityRef)item;
            SecCertificateRef certRef = NULL;
            if (SecIdentityCopyCertificate(identity, &certRef) == errSecSuccess && certRef) {
                CFDataRef der = SecCertificateCopyData(certRef);
                if (der) _certDerData = (__bridge_transfer NSData *)der;
                CFRelease(certRef);
            }
            const void *vals[] = { identity };
            _certs = CFArrayCreate(kCFAllocatorDefault, vals, 1, &kCFTypeArrayCallBacks);
            CFRelease(item);
            if (_certs) return YES;
        }
    }

    NSData *p12Data = [NSData dataWithContentsOfFile:_p12Path];
    if (!p12Data) return NO;
    NSDictionary *opts = @{ (__bridge id)kSecImportExportPassphrase : _p12Password };
    CFArrayRef items = NULL;
    OSStatus st = SecPKCS12Import((__bridge CFDataRef)p12Data, (__bridge CFDictionaryRef)opts, &items);
    if (st != errSecSuccess || !items || CFArrayGetCount(items) == 0) {
        if (items) CFRelease(items);
        return NO;
    }
    CFDictionaryRef first = (CFDictionaryRef)CFArrayGetValueAtIndex(items, 0);
    SecIdentityRef identity = (SecIdentityRef)CFDictionaryGetValue(first, kSecImportItemIdentity);
    if (!identity) { CFRelease(items); return NO; }
    SecCertificateRef certRef = NULL;
    if (SecIdentityCopyCertificate(identity, &certRef) == errSecSuccess && certRef) {
        CFDataRef der = SecCertificateCopyData(certRef);
        if (der) _certDerData = (__bridge_transfer NSData *)der;
        CFRelease(certRef);
    }
    const void *vals[] = { identity };
    _certs = CFArrayCreate(kCFAllocatorDefault, vals, 1, &kCFTypeArrayCallBacks);
    CFRelease(items);
    return _certs != NULL;
}

- (BOOL)verifyUser:(const char *)user pass:(const char *)pass {
    if (_username.length == 0 && _password.length == 0) return YES;
    NSString *u = user ? [NSString stringWithUTF8String:user] : @"";
    NSString *p = pass ? [NSString stringWithUTF8String:pass] : @"";
    return ([u caseInsensitiveCompare:_username] == NSOrderedSame && [p isEqualToString:_password]);
}

- (BOOL)upgradeSessionToTls:(RDPClientSession *)s {
    SSLContextRef ssl = SSLCreateContext(kCFAllocatorDefault, kSSLServerSide, kSSLStreamType);
    if (!ssl) return NO;
    SSLSetIOFuncs(ssl, sslReadFunc, sslWriteFunc);
    SSLSetConnection(ssl, (SSLConnectionRef)(intptr_t)s->_fd);
    SSLSetProtocolVersionMin(ssl, kTLSProtocol12);
    if (SSLSetCertificate(ssl, _certs) != noErr) { CFRelease(ssl); return NO; }

    // Handshake with non-blocking socket + timeout so stalled clients never hang a worker thread
    int fl = fcntl(s->_fd, F_GETFL, 0);
    if (fl >= 0) fcntl(s->_fd, F_SETFL, fl | O_NONBLOCK);

    uint64_t deadline = nowMs() + 10000;
    OSStatus st = errSSLWouldBlock;
    while (!atomic_load(&s->_closed)) {
        st = SSLHandshake(ssl);
        if (st == noErr) break;
        if (st == errSSLWouldBlock) {
            if (nowMs() > deadline) { st = errSSLClosedAbort; break; }
            struct pollfd pfd = { s->_fd, POLLIN | POLLOUT, 0 };
            poll(&pfd, 1, 20);
            continue;
        }
        break;
    }
    if (st != noErr) {
        [self.delegate rdpLog:[NSString stringWithFormat:@"[RDP-C++] SSLHandshake failed status=%d", (int)st]];
        CFRelease(ssl);
        return NO;
    }
    pthread_mutex_lock(&s->_sslLock);
    s->_ssl = ssl;
    s->_useTls = YES;
    pthread_mutex_unlock(&s->_sslLock);
    return YES;
}

static int cbReadExact(void *ud, uint8_t *dst, size_t len) {
    RDPClientSession *s = (__bridge RDPClientSession *)ud;
    if (!s->_useTls) return rawReadExact(s->_fd, dst, len, &s->_closed);
    size_t got = 0;
    while (got < len && !atomic_load(&s->_closed)) {
        size_t chunk = 0;
        pthread_mutex_lock(&s->_sslLock);
        OSStatus st = (atomic_load(&s->_closed) || !s->_ssl) ? errSSLClosedAbort : SSLRead(s->_ssl, dst + got, len - got, &chunk);
        pthread_mutex_unlock(&s->_sslLock);
        got += chunk;
        if (got >= len) return 1;
        if (st == errSSLWouldBlock || st == noErr) {
            struct pollfd pfd = { s->_fd, POLLIN, 0 };
            int pr = poll(&pfd, 1, 20);
            if (pr < 0 && errno != EINTR) return 0;
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
            continue;
        }
        return 0;
    }
    return got >= len ? 1 : 0;
}

static int cbWriteAll(void *ud, const uint8_t *src, size_t len) {
    RDPClientSession *s = (__bridge RDPClientSession *)ud;
    if (!s->_useTls) return rawWriteAll(s->_fd, src, len, &s->_closed);
    size_t sent = 0;
    uint64_t deadline = nowMs() + 3000; // 3s hard write deadline prevents stalled clients from hanging
    while (sent < len && !atomic_load(&s->_closed)) {
        size_t chunk = 0;
        pthread_mutex_lock(&s->_sslLock);
        OSStatus st = (atomic_load(&s->_closed) || !s->_ssl) ? errSSLClosedAbort : SSLWrite(s->_ssl, src + sent, len - sent, &chunk);
        pthread_mutex_unlock(&s->_sslLock);
        sent += chunk;
        if (sent >= len) return 1;
        if (st == errSSLWouldBlock || st == noErr) {
            if (nowMs() > deadline) {
                atomic_store(&s->_closed, YES);
                if (s->_fd >= 0) shutdown(s->_fd, SHUT_RDWR);
                return 0;
            }
            struct pollfd pfd = { s->_fd, POLLOUT, 0 };
            int pr = poll(&pfd, 1, 20);
            if (pr < 0 && errno != EINTR) return 0;
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
            continue;
        }
        return 0;
    }
    return sent >= len ? 1 : 0;
}

static int cbUpgradeTls(void *ud) {
    RDPClientSession *s = (__bridge RDPClientSession *)ud;
    RDPTlsServer *srv = s->_server;
    return srv ? ([srv upgradeSessionToTls:s] ? 1 : 0) : 0;
}
static void cbClose(void *ud) { [(__bridge RDPClientSession *)ud closeTransport]; }
static int cbVerifyCreds(void *ud, const char *u, const char *p) {
    RDPTlsServer *srv = ((__bridge RDPClientSession *)ud)->_server;
    return srv ? ([srv verifyUser:u pass:p] ? 1 : 0) : 0;
}
static void cbReady(void *ud, int w, int h, int sc, int codec) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpSessionReadyWithWidth:w height:h scalePercent:sc codec:codec];
}
static void cbResize(void *ud, int w, int h, int sc) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpResizeRequestedWithWidth:w height:h scalePercent:sc];
}
static void cbKey(void *ud, uint16_t scan, int ext, int down) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpKeyEventWithScanCode:scan extended:(ext != 0) down:(down != 0)];
}
static void cbUnicode(void *ud, uint16_t unit, int down) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpUnicodeEventWithUtf16Unit:unit down:(down != 0)];
}
static void cbMouseMove(void *ud, float nx, float ny) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpMouseMoveWithNormX:nx normY:ny];
}
static void cbMouseButton(void *ud, float nx, float ny, uint8_t btn, int down) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpMouseButtonWithNormX:nx normY:ny button:btn down:(down != 0)];
}
static void cbMouseWheel(void *ud, float nx, float ny, int32_t dx, int32_t dy) {
    [((__bridge RDPClientSession *)ud)->_server.delegate rdpMouseWheelWithNormX:nx normY:ny deltaX:dx deltaY:dy];
}
static void cbClipboard(void *ud, const char *utf8) {
    if (utf8) [((__bridge RDPClientSession *)ud)->_server.delegate rdpClipboardTextReceived:[NSString stringWithUTF8String:utf8]];
}
static void cbReqKeyframe(void *ud) { [((__bridge RDPClientSession *)ud)->_server.delegate rdpRequestKeyframe]; }
static void cbLog(void *ud, const char *msg) {
    if (msg) [((__bridge RDPClientSession *)ud)->_server.delegate rdpLog:[NSString stringWithFormat:@"[RDP-C++] %s", msg]];
}

- (BOOL)start {
    if (![self loadCertificate]) return NO;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NO;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        close(fd);
        return NO;
    }

    _listenFd = fd;
    _stopped = NO;
    [self.delegate rdpLog:[NSString stringWithFormat:@"[RDP-C++] NLA/TLS/RDPGFX server listening on 0.0.0.0:%u (codec=%@, NLA=%s)",
                           _port, _codecPreference, (_username.length > 0 && _password.length > 0 && _certDerData.length > 0) ? "ON" : "OFF"]];

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [self acceptLoop];
    });
    return YES;
}

- (void)acceptLoop {
    while (!_stopped && _listenFd >= 0) {
        struct sockaddr_in caddr;
        socklen_t len = sizeof(caddr);
        int cfd = accept(_listenFd, (struct sockaddr *)&caddr, &len);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int yes = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
        setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
        int bufSz = 4 * 1024 * 1024;
        setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
        setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));

        char ip[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &caddr.sin_addr, ip, sizeof(ip));
        [self.delegate rdpLog:[NSString stringWithFormat:@"[RDP-C++] Client connected from %s:%u", ip, ntohs(caddr.sin_port)]];

        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
            [self handleClientFd:cfd];
        });
    }
}

- (void)handleClientFd:(int)cfd {
    RDPClientSession *sess = [[RDPClientSession alloc] initWithFd:cfd server:self];

    LrdpRdpCallbacks cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.userData = (__bridge void *)sess;
    cbs.readExact = cbReadExact;
    cbs.writeAll = cbWriteAll;
    cbs.upgradeToTls = cbUpgradeTls;
    cbs.closeConn = cbClose;
    cbs.verifyCredentials = cbVerifyCreds;
    cbs.onSessionReady = cbReady;
    cbs.onResizeRequest = cbResize;
    cbs.onKeyEvent = cbKey;
    cbs.onUnicodeEvent = cbUnicode;
    cbs.onMouseMove = cbMouseMove;
    cbs.onMouseButton = cbMouseButton;
    cbs.onMouseWheel = cbMouseWheel;
    cbs.onClipboardText = cbClipboard;
    cbs.onRequestKeyframe = cbReqKeyframe;
    cbs.onLog = cbLog;

    LrdpRdpSessionOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.username = _username.UTF8String;
    opts.password = _password.UTF8String;
    opts.codecPreference = _codecPreference.UTF8String;
    opts.quant = _quant;
    opts.maxInFlightFrames = _maxInFlightFrames;
    opts.hideClientCursor = _hideClientCursor ? 1 : 0;
    opts.serverCertDer = (const uint8_t *)_certDerData.bytes;
    opts.serverCertDerLen = _certDerData.length;

    sess->_handle = lrdp_rdp_session_create(&cbs, &opts);

    [_lock lock];
    RDPClientSession *old = _activeSession;
    _activeSession = sess;
    [_lock unlock];
    if (old) [old closeTransport];

    lrdp_rdp_session_run(sess->_handle);

    BOOL wasActive = NO;
    [_lock lock];
    if (_activeSession == sess) {
        _activeSession = nil;
        wasActive = YES;
    }
    [_lock unlock];

    [sess cleanupSslAndFd];
    [self.delegate rdpLog:@"[RDP-C++] Client session ended"];
    if (wasActive) {
        [self.delegate rdpClientDisconnected];
    }
}

- (void)pushVideoAnnexB:(NSData *)annexB width:(int)width height:(int)height isKeyFrame:(BOOL)isKeyFrame codec:(int)codec {
    RDPClientSession *s = [self currentActiveSession];
    if (s && !atomic_load(&s->_closed) && s->_handle && lrdp_rdp_session_is_ready(s->_handle) != 0) {
        lrdp_rdp_session_push_video(s->_handle, (const uint8_t *)annexB.bytes, annexB.length, width, height, isKeyFrame ? 1 : 0, codec);
    }
}

- (void)pushClipboardText:(NSString *)utf8Text {
    if (!utf8Text) return;
    RDPClientSession *s = [self currentActiveSession];
    if (s && !atomic_load(&s->_closed) && s->_handle && lrdp_rdp_session_is_ready(s->_handle) != 0) {
        lrdp_rdp_session_push_clipboard(s->_handle, utf8Text.UTF8String);
    }
}

- (void)pushAudioPcm:(NSData *)pcmData {
    if (pcmData.length == 0) return;
    RDPClientSession *s = [self currentActiveSession];
    if (s && !atomic_load(&s->_closed) && s->_handle && lrdp_rdp_session_is_audio_ready(s->_handle) != 0) {
        lrdp_rdp_session_push_audio_pcm(s->_handle, (const uint8_t *)pcmData.bytes, pcmData.length);
    }
}

- (void)stop {
    _stopped = YES;
    if (_listenFd >= 0) { close(_listenFd); _listenFd = -1; }
    RDPClientSession *s = [self currentActiveSession];
    if (s) [s closeTransport];
}

@end

#pragma clang diagnostic pop
