import Foundation
import Darwin

enum Proto {
    static let magic: UInt32 = 0x5044524C
    static let version: UInt16 = 2
    static let headerSize = 20

    static let msgClientHello: UInt16 = 1
    static let msgServerHello: UInt16 = 2
    static let msgVideoFrame: UInt16 = 3
    static let msgRequestIDR: UInt16 = 4
    static let msgResizeRequest: UInt16 = 5
    static let msgMouseMove: UInt16 = 10
    static let msgMouseButton: UInt16 = 11
    static let msgMouseWheel: UInt16 = 12
    static let msgKeyEvent: UInt16 = 13
    static let msgUnicodeEvent: UInt16 = 14
    static let msgCursorMode: UInt16 = 15
    static let msgClipboardText: UInt16 = 20
    static let msgAudioPcm: UInt16 = 21
    static let msgPing: UInt16 = 30
    static let msgPong: UInt16 = 31

    static let codecH264: UInt32 = 1
    static let codecHEVC: UInt32 = 2
    static let codecHEVC10: UInt32 = 3

    static let frameFlagKey: UInt32 = 1 << 0
    static let frameFlagHevc: UInt32 = 1 << 2
    static let frameFlag10Bit: UInt32 = 1 << 3

    static let helloFlagAudio: UInt32 = 1 << 2
    static let helloFlagAutoShortcuts: UInt32 = 1 << 3

    static func nowUs() -> UInt64 {
        var ts = timespec()
        clock_gettime(CLOCK_UPTIME_RAW, &ts)
        return UInt64(ts.tv_sec) * 1_000_000 + UInt64(ts.tv_nsec) / 1_000
    }

    static func appendU16(_ d: inout Data, _ v: UInt16) {
        var le = v.littleEndian; withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
    }
    static func appendU32(_ d: inout Data, _ v: UInt32) {
        var le = v.littleEndian; withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
    }
    static func appendI32(_ d: inout Data, _ v: Int32) {
        var le = v.littleEndian; withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
    }
    static func appendU64(_ d: inout Data, _ v: UInt64) {
        var le = v.littleEndian; withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
    }
    static func appendF32(_ d: inout Data, _ v: Float) {
        appendU32(&d, v.bitPattern)
    }

    static func readU16(_ d: Data, _ o: Int) -> UInt16 {
        UInt16(d[d.startIndex + o]) | (UInt16(d[d.startIndex + o + 1]) << 8)
    }
    static func readU32(_ d: Data, _ o: Int) -> UInt32 {
        let i = d.startIndex + o
        return UInt32(d[i]) | (UInt32(d[i+1]) << 8) | (UInt32(d[i+2]) << 16) | (UInt32(d[i+3]) << 24)
    }
    static func readU64(_ d: Data, _ o: Int) -> UInt64 {
        UInt64(readU32(d, o)) | (UInt64(readU32(d, o + 4)) << 32)
    }
}

struct ServerHelloMsg {
    let width: UInt32
    let height: UInt32
    let logicalWidth: UInt32
    let logicalHeight: UInt32
    let fps: UInt32
    let codec: UInt32
    let flags: UInt32
}

struct VideoFrameMsg {
    let captureTimeUs: UInt64
    let encodeTimeUs: UInt64
    let width: UInt32
    let height: UInt32
    let frameIndex: UInt32
    let flags: UInt32
    let annexB: Data
}

final class ViewerNetClient {
    var onServerHello: ((ServerHelloMsg) -> Void)?
    var onVideoFrame: ((VideoFrameMsg) -> Void)?
    var onAudioPcm: ((Data) -> Void)?
    var onPong: ((UInt64) -> Void)?
    var onClipboard: ((String) -> Void)?
    var onDisconnected: (() -> Void)?

    private var fd: Int32 = -1
    private let sendLock = NSLock()
    private var seq: UInt32 = 0
    private var stopping = false

    var isConnected: Bool {
        sendLock.lock(); defer { sendLock.unlock() }
        return fd >= 0
    }

    func connect(host: String, port: UInt16) -> Bool {
        disconnect()
        signal(SIGPIPE, SIG_IGN)
        var hints = addrinfo()
        hints.ai_family = AF_INET
        hints.ai_socktype = SOCK_STREAM
        hints.ai_protocol = IPPROTO_TCP

        var res: UnsafeMutablePointer<addrinfo>?
        guard getaddrinfo(host, "\(port)", &hints, &res) == 0, let info = res else { return false }
        defer { freeaddrinfo(res) }

        let s = socket(info.pointee.ai_family, info.pointee.ai_socktype, info.pointee.ai_protocol)
        guard s >= 0 else { return false }

        var yes: Int32 = 1
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &yes, socklen_t(MemoryLayout<Int32>.size))
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
        var bufSz: Int32 = 8 * 1024 * 1024
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &bufSz, socklen_t(MemoryLayout<Int32>.size))
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, &bufSz, socklen_t(MemoryLayout<Int32>.size))

        guard Darwin.connect(s, info.pointee.ai_addr, info.pointee.ai_addrlen) == 0 else {
            Darwin.close(s)
            return false
        }

        sendLock.lock()
        fd = s
        seq = 0
        stopping = false
        sendLock.unlock()

        DispatchQueue.global(qos: .userInteractive).async { [weak self] in
            self?.readLoop(sock: s)
        }
        return true
    }

    func disconnect() {
        sendLock.lock()
        stopping = true
        let s = fd
        fd = -1
        sendLock.unlock()
        if s >= 0 {
            Darwin.shutdown(s, SHUT_RDWR)
            Darwin.close(s)
        }
    }

    private func sendPacket(type: UInt16, flags: UInt32 = 0, payload: Data) {
        sendLock.lock()
        let s = fd
        guard s >= 0 else { sendLock.unlock(); return }
        seq &+= 1
        let curSeq = seq
        var pkt = Data(capacity: Proto.headerSize + payload.count)
        Proto.appendU32(&pkt, Proto.magic)
        Proto.appendU16(&pkt, Proto.version)
        Proto.appendU16(&pkt, type)
        Proto.appendU32(&pkt, flags)
        Proto.appendU32(&pkt, UInt32(payload.count))
        Proto.appendU32(&pkt, curSeq)
        pkt.append(payload)

        let total = pkt.count
        var sent = 0
        let ok = pkt.withUnsafeBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            while sent < total {
                let n = Darwin.send(s, base.advanced(by: sent), total - sent, 0)
                if n > 0 { sent += n }
                else if n < 0 && errno == EINTR { continue }
                else { return false }
            }
            return true
        }
        if !ok {
            Darwin.shutdown(s, SHUT_RDWR)
            Darwin.close(s)
            fd = -1
        }
        sendLock.unlock()
    }

    func sendClientHello(width: UInt32, height: UInt32, fps: UInt32, bitrate: UInt32, codec: UInt32, enableAudio: Bool) {
        var d = Data(capacity: 24)
        Proto.appendU32(&d, width)
        Proto.appendU32(&d, height)
        Proto.appendU32(&d, fps)
        Proto.appendU32(&d, bitrate)
        Proto.appendU32(&d, codec)
        Proto.appendU32(&d, 100)
        let flags = (enableAudio ? Proto.helloFlagAudio : 0) | Proto.helloFlagAutoShortcuts
        sendPacket(type: Proto.msgClientHello, flags: flags, payload: d)
    }

    func sendPing() {
        var d = Data(capacity: 16)
        Proto.appendU64(&d, Proto.nowUs())
        Proto.appendU64(&d, 0)
        sendPacket(type: Proto.msgPing, payload: d)
    }

    func sendMouseMove(nx: Float, ny: Float) {
        var d = Data(capacity: 12)
        Proto.appendF32(&d, nx); Proto.appendF32(&d, ny); Proto.appendU32(&d, 0)
        sendPacket(type: Proto.msgMouseMove, payload: d)
    }

    func sendMouseButton(nx: Float, ny: Float, button: UInt8, down: Bool) {
        var d = Data(capacity: 16)
        Proto.appendF32(&d, nx); Proto.appendF32(&d, ny)
        d.append(button); d.append(down ? 1 : 0); Proto.appendU16(&d, 0); Proto.appendU32(&d, 0)
        sendPacket(type: Proto.msgMouseButton, payload: d)
    }

    func sendMouseWheel(nx: Float, ny: Float, dx: Int32, dy: Int32) {
        var d = Data(capacity: 16)
        Proto.appendF32(&d, nx); Proto.appendF32(&d, ny)
        Proto.appendI32(&d, dx); Proto.appendI32(&d, dy)
        sendPacket(type: Proto.msgMouseWheel, payload: d)
    }

    func sendKey(scan: UInt16, vk: UInt16, flags: UInt32) {
        var d = Data(capacity: 8)
        Proto.appendU16(&d, scan); Proto.appendU16(&d, vk); Proto.appendU32(&d, flags)
        sendPacket(type: Proto.msgKeyEvent, payload: d)
    }

    func sendUnicode(_ unit: UInt16, down: Bool) {
        var d = Data(capacity: 4)
        Proto.appendU16(&d, unit); d.append(down ? 1 : 0); d.append(0)
        sendPacket(type: Proto.msgUnicodeEvent, payload: d)
    }

    private func readExact(_ s: Int32, _ count: Int) -> Data? {
        if count == 0 { return Data() }
        var data = Data(count: count)
        var got = 0
        let ok = data.withUnsafeMutableBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            while got < count {
                let n = Darwin.recv(s, base.advanced(by: got), count - got, 0)
                if n > 0 { got += n }
                else if n < 0 && errno == EINTR { continue }
                else { return false }
            }
            return true
        }
        return ok ? data : nil
    }

    private func readLoop(sock: Int32) {
        while true {
            guard let hdr = readExact(sock, Proto.headerSize) else { break }
            let magic = Proto.readU32(hdr, 0)
            let type = Proto.readU16(hdr, 6)
            let size = Proto.readU32(hdr, 12)
            guard magic == Proto.magic, size <= 33_554_432 else { break }
            guard let payload = readExact(sock, Int(size)) else { break }

            switch type {
            case Proto.msgServerHello where payload.count >= 28:
                onServerHello?(ServerHelloMsg(
                    width: Proto.readU32(payload, 0), height: Proto.readU32(payload, 4),
                    logicalWidth: Proto.readU32(payload, 8), logicalHeight: Proto.readU32(payload, 12),
                    fps: Proto.readU32(payload, 16), codec: Proto.readU32(payload, 20),
                    flags: Proto.readU32(payload, 24)
                ))
            case Proto.msgVideoFrame where payload.count > 32:
                let annexB = payload.subdata(in: 32..<payload.count)
                onVideoFrame?(VideoFrameMsg(
                    captureTimeUs: Proto.readU64(payload, 0), encodeTimeUs: Proto.readU64(payload, 8),
                    width: Proto.readU32(payload, 16), height: Proto.readU32(payload, 20),
                    frameIndex: Proto.readU32(payload, 24), flags: Proto.readU32(payload, 28),
                    annexB: annexB
                ))
            case Proto.msgAudioPcm where payload.count > 16:
                onAudioPcm?(payload.subdata(in: 16..<payload.count))
            case Proto.msgPong where payload.count >= 16:
                onPong?(Proto.readU64(payload, 0))
            case Proto.msgClipboardText:
                if let str = String(data: payload, encoding: .utf8) { onClipboard?(str) }
            default:
                break
            }
        }
        sendLock.lock()
        let wasStopping = stopping
        if fd == sock { fd = -1 }
        sendLock.unlock()
        Darwin.close(sock)
        if !wasStopping { onDisconnected?() }
    }
}
