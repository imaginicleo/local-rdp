#ifndef LOCAL_RDP_PROTO_H
#define LOCAL_RDP_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Wire protocol magic: 'L','R','D','P' (little-endian 0x5044524C)
#define LRDP_MAGIC           0x5044524CU
#define LRDP_PROTO_VERSION   2U
#define LRDP_DEFAULT_PORT    3399U
#define LRDP_MAX_PAYLOAD     33554432U // 32 MiB safety cap

// Message types
typedef enum LrdpMsgType {
    LRDP_MSG_CLIENT_HELLO     = 1,   // Viewer -> Host: capabilities & desired resolution
    LRDP_MSG_SERVER_HELLO     = 2,   // Host -> Viewer: active stream config
    LRDP_MSG_VIDEO_FRAME      = 3,   // Host -> Viewer: encoded H.264/HEVC/AV1 frame
    LRDP_MSG_REQUEST_IDR      = 4,   // Viewer -> Host: request immediate keyframe
    LRDP_MSG_RESIZE_REQUEST   = 5,   // Viewer -> Host: request virtual display resize
    LRDP_MSG_MOUSE_MOVE       = 10,  // Viewer -> Host: normalized mouse position
    LRDP_MSG_MOUSE_BUTTON     = 11,  // Viewer -> Host: mouse button down/up
    LRDP_MSG_MOUSE_WHEEL      = 12,  // Viewer -> Host: scroll wheel deltas
    LRDP_MSG_KEY_EVENT        = 13,  // Viewer -> Host: keyboard key down/up
    LRDP_MSG_UNICODE_EVENT    = 14,  // Viewer -> Host: UTF-16LE Unicode character (Chinese IME)
    LRDP_MSG_CURSOR_MODE      = 15,  // Viewer -> Host: toggle host-rendered cursor (0=local 0ms, 1=host)
    LRDP_MSG_CLIPBOARD_TEXT   = 20,  // Bidirectional: UTF-8 clipboard text
    LRDP_MSG_AUDIO_PCM        = 21,  // Host -> Viewer: 48kHz stereo 16-bit PCM audio
    LRDP_MSG_PING             = 30,  // Viewer -> Host: RTT ping
    LRDP_MSG_PONG             = 31,  // Host -> Viewer: RTT pong
} LrdpMsgType;

// Codec IDs
typedef enum LrdpCodec {
    LRDP_CODEC_H264       = 1,       // H.264 High 8-bit (NV12)
    LRDP_CODEC_HEVC       = 2,       // H.265/HEVC Main 8-bit (NV12)
    LRDP_CODEC_HEVC_10BIT = 3,       // H.265/HEVC Main10 10-bit (P010)
    LRDP_CODEC_AV1_10BIT  = 4,       // AV1 Main 10-bit (P010, e.g. RTX 5080 NVENC -> Apple M4 VT)
} LrdpCodec;

// Frame flags
#define LRDP_FRAME_FLAG_KEYFRAME      (1U << 0)
#define LRDP_FRAME_FLAG_DISCONTINUITY (1U << 1)
#define LRDP_FRAME_FLAG_HEVC          (1U << 2)
#define LRDP_FRAME_FLAG_10BIT         (1U << 3)
#define LRDP_FRAME_FLAG_AV1           (1U << 4)

// Client Hello flags
#define LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY (1U << 0)
#define LRDP_HELLO_FLAG_SWAP_CTRL_CMD       (1U << 1)
#define LRDP_HELLO_FLAG_ENABLE_AUDIO        (1U << 2)
#define LRDP_HELLO_FLAG_AUTO_SHORTCUTS      (1U << 3)
#define LRDP_HELLO_FLAG_LOCAL_CURSOR        (1U << 4)

// Mouse button IDs
typedef enum LrdpMouseButton {
    LRDP_MOUSE_LEFT   = 0,
    LRDP_MOUSE_RIGHT  = 1,
    LRDP_MOUSE_MIDDLE = 2,
    LRDP_MOUSE_X1     = 3,
    LRDP_MOUSE_X2     = 4,
} LrdpMouseButton;

// Key event flags
#define LRDP_KEY_FLAG_DOWN     (1U << 0)
#define LRDP_KEY_FLAG_EXTENDED (1U << 1)
#define LRDP_KEY_FLAG_REPEAT   (1U << 2)

#if defined(_MSC_VER)
#pragma pack(push, 1)
#define LRDP_PACKED
#else
#define LRDP_PACKED __attribute__((packed))
#endif

// Fixed 20-byte packet header (all fields little-endian)
typedef struct LRDP_PACKED LrdpHeader {
    uint32_t magic;        // LRDP_MAGIC
    uint16_t version;      // LRDP_PROTO_VERSION
    uint16_t type;         // LrdpMsgType
    uint32_t flags;        // Message-specific flags
    uint32_t payloadSize;  // Number of bytes following this header
    uint32_t seq;          // Monotonic sequence number per sender
} LrdpHeader;

// LRDP_MSG_CLIENT_HELLO (24 bytes)
typedef struct LRDP_PACKED LrdpClientHello {
    uint32_t desiredWidth;   // 0 = keep host current display
    uint32_t desiredHeight;  // 0 = keep host current display
    uint32_t desiredFps;     // e.g., 60 / 120 / 160
    uint32_t desiredBitrate; // bits per second, 0 = host default
    uint32_t codec;          // LrdpCodec
    uint32_t scaleFactor;    // 1/2 or HiDPI percent >= 100 (e.g. 125, 150, 200)
} LrdpClientHello;

// LRDP_MSG_SERVER_HELLO (28 bytes)
typedef struct LRDP_PACKED LrdpServerHello {
    uint32_t width;          // Encoded pixel width
    uint32_t height;         // Encoded pixel height
    uint32_t logicalWidth;   // Logical points width
    uint32_t logicalHeight;  // Logical points height
    uint32_t fps;            // Target FPS
    uint32_t codec;          // LrdpCodec
    uint32_t flags;          // Bit 0: using virtual display
} LrdpServerHello;

// LRDP_MSG_VIDEO_FRAME prefix (32 bytes) followed by raw Annex-B / OBU frame bytes
typedef struct LRDP_PACKED LrdpVideoFrameMeta {
    uint64_t captureTimeUs;  // Host monotonic timestamp when frame was captured (us)
    uint64_t encodeTimeUs;   // Host encode duration (us)
    uint32_t width;          // Pixel width of this frame
    uint32_t height;         // Pixel height of this frame
    uint32_t frameIndex;     // Monotonic frame counter
    uint32_t flags;          // LRDP_FRAME_FLAG_*
} LrdpVideoFrameMeta;

// LRDP_MSG_RESIZE_REQUEST (16 bytes)
typedef struct LRDP_PACKED LrdpResizeRequest {
    uint32_t width;          // Desired pixel width (clamped to even)
    uint32_t height;         // Desired pixel height (clamped to even)
    uint32_t scaleFactor;    // 1/2 or HiDPI percent >= 100
    uint32_t fps;            // 60 / 120 / 160
} LrdpResizeRequest;

// LRDP_MSG_MOUSE_MOVE (12 bytes)
typedef struct LRDP_PACKED LrdpMouseMove {
    float normX;             // [0.0, 1.0]
    float normY;             // [0.0, 1.0]
    uint32_t flags;          // Reserved (0)
} LrdpMouseMove;

// LRDP_MSG_MOUSE_BUTTON (16 bytes)
typedef struct LRDP_PACKED LrdpMouseButtonEvent {
    float normX;
    float normY;
    uint8_t button;          // LrdpMouseButton
    uint8_t down;            // 1 = down, 0 = up
    uint16_t reserved;       // 0
    uint32_t clickCount;     // 0 = auto detect on host
} LrdpMouseButtonEvent;

// LRDP_MSG_MOUSE_WHEEL (16 bytes)
typedef struct LRDP_PACKED LrdpMouseWheelEvent {
    float normX;
    float normY;
    int32_t deltaX;          // Horizontal wheel units (120 per notch)
    int32_t deltaY;          // Vertical wheel units (120 per notch, + = up)
} LrdpMouseWheelEvent;

// LRDP_MSG_KEY_EVENT (8 bytes)
typedef struct LRDP_PACKED LrdpKeyEvent {
    uint16_t scanCode;       // Windows PS/2 Set-1 scancode
    uint16_t vkCode;         // Windows Virtual-Key code
    uint32_t flags;          // LRDP_KEY_FLAG_*
} LrdpKeyEvent;

// LRDP_MSG_UNICODE_EVENT (4 bytes)
typedef struct LRDP_PACKED LrdpUnicodeEvent {
    uint16_t utf16Unit;      // UTF-16LE code unit (supports surrogate pairs)
    uint8_t  down;           // 1 = down, 0 = up
    uint8_t  reserved;       // 0
} LrdpUnicodeEvent;

// LRDP_MSG_CURSOR_MODE (4 bytes)
typedef struct LRDP_PACKED LrdpCursorMode {
    uint8_t  showServerCursor; // 1 = host renders cursor, 0 = 0ms local cursor
    uint8_t  reserved[3];
} LrdpCursorMode;

// LRDP_MSG_AUDIO_PCM prefix (16 bytes) followed by interleaved s16le PCM samples
typedef struct LRDP_PACKED LrdpAudioMeta {
    uint64_t captureTimeUs;  // Host monotonic timestamp (us)
    uint32_t sampleRate;     // 48000
    uint16_t channels;       // 2
    uint16_t bitsPerSample;  // 16
} LrdpAudioMeta;

// LRDP_MSG_PING / LRDP_MSG_PONG (16 bytes)
typedef struct LRDP_PACKED LrdpPingPong {
    uint64_t clientTimeUs;
    uint64_t serverTimeUs;
} LrdpPingPong;

#if defined(_MSC_VER)
#pragma pack(pop)
#endif

#ifdef __cplusplus
}
#endif

#endif // LOCAL_RDP_PROTO_H
