#ifndef LRDP_RDP_SERVER_C_H
#define LRDP_RDP_SERVER_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LRDP_RDP_CODEC_H264 1
#define LRDP_RDP_CODEC_HEVC 2

typedef struct LrdpRdpSessionHandle LrdpRdpSessionHandle;

typedef struct LrdpRdpSessionOptions {
    const char* username;         // Non-empty enables NLA/CredSSP
    const char* password;
    const char* codecPreference;  // "auto", "hevc", "h264"
    uint8_t quant;                // 18..30 (default 22)
    uint32_t maxInFlightFrames;   // default 8
    int hideClientCursor;         // 0 = zero-latency local cursor, 1 = server-rendered cursor
    const uint8_t* serverCertDer; // DER TLS cert for CredSSP pubKeyAuth
    size_t serverCertDerLen;
} LrdpRdpSessionOptions;

typedef struct LrdpRdpCallbacks {
    void* userData;
    int (*readExact)(void* userData, uint8_t* dst, size_t len);
    int (*writeAll)(void* userData, const uint8_t* src, size_t len);
    int (*upgradeToTls)(void* userData);
    void (*closeConn)(void* userData);

    int (*verifyCredentials)(void* userData, const char* username, const char* password);
    void (*onSessionReady)(void* userData, int width, int height, int scalePercent, int codec);
    void (*onResizeRequest)(void* userData, int width, int height, int scalePercent);
    void (*onKeyEvent)(void* userData, uint16_t scanCode, int extended, int down);
    void (*onUnicodeEvent)(void* userData, uint16_t utf16Unit, int down);
    void (*onMouseMove)(void* userData, float normX, float normY);
    void (*onMouseButton)(void* userData, float normX, float normY, uint8_t button, int down);
    void (*onMouseWheel)(void* userData, float normX, float normY, int32_t deltaX, int32_t deltaY);
    void (*onClipboardText)(void* userData, const char* utf8Text);
    void (*onRequestKeyframe)(void* userData);
    void (*onLog)(void* userData, const char* msg);
} LrdpRdpCallbacks;

LrdpRdpSessionHandle* lrdp_rdp_session_create(const LrdpRdpCallbacks* callbacks, const LrdpRdpSessionOptions* options);
void lrdp_rdp_session_destroy(LrdpRdpSessionHandle* handle);
int lrdp_rdp_session_run(LrdpRdpSessionHandle* handle);
int lrdp_rdp_session_push_video(LrdpRdpSessionHandle* handle, const uint8_t* annexB, size_t len,
                                int width, int height, int isKeyFrame, int codec);
int lrdp_rdp_session_push_clipboard(LrdpRdpSessionHandle* handle, const char* utf8Text);
int lrdp_rdp_session_push_audio_pcm(LrdpRdpSessionHandle* handle, const uint8_t* pcmData, size_t len);
int lrdp_rdp_session_is_ready(LrdpRdpSessionHandle* handle);
int lrdp_rdp_session_is_audio_ready(LrdpRdpSessionHandle* handle);
int lrdp_rdp_session_negotiated_codec(LrdpRdpSessionHandle* handle);
void lrdp_rdp_session_stop(LrdpRdpSessionHandle* handle);

#ifdef __cplusplus
}
#endif

#endif // LRDP_RDP_SERVER_C_H
