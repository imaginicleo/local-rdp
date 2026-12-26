#ifndef LOCAL_RDP_PROTO_H
#define LOCAL_RDP_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Wire protocol magic: 'L','R','D','P' (little-endian 0x5044524C)
#define LRDP_MAGIC           0x5044524CU
#define LRDP_PROTO_VERSION   1U
#define LRDP_DEFAULT_PORT    3399U
#define LRDP_MAX_PAYLOAD     33554432U // 32 MiB safety cap

// Message types
typedef enum LrdpMsgType {
    LRDP_MSG_CLIENT_HELLO     = 1,   // Client -> Server: capabilities & desired resolution
    LRDP_MSG_SERVER_HELLO     = 2,   // Server -> Client: active stream config
    LRDP_MSG_VIDEO_FRAME      = 3,   // Server -> Client: encoded H.264/HEVC Annex-B frame
    LRDP_MSG_REQUEST_IDR      = 4,   // Client -> Server: request immediate keyframe
    LRDP_MSG_RESIZE_REQUEST   = 5,   // Client -> Server: request virtual display resize
    LRDP_MSG_MOUSE_MOVE       = 10,  // Client -> Server: normalized mouse position
    LRDP_MSG_MOUSE_BUTTON     = 11,  // Client -> Server: mouse button down/up
    LRDP_MSG_MOUSE_WHEEL      = 12,  // Client -> Server: scroll wheel deltas
    LRDP_MSG_KEY_EVENT        = 13,  // Client -> Server: keyboard key down/up
    LRDP_MSG_CLIPBOARD_TEXT   = 20,  // Bidirectional: UTF-8 clipboard text
    LRDP_MSG_PING             = 30,  // Client -> Server: RTT ping
    LRDP_MSG_PONG             = 31,  // Server -> Client: RTT pong
} LrdpMsgType;

// Codec IDs
typedef enum LrdpCodec {
    LRDP_CODEC_H264 = 1,
    LRDP_CODEC_HEVC = 2,
} LrdpCodec;

// Frame flags
#define LRDP_FRAME_FLAG_KEYFRAME   (1U << 0)
#define LRDP_FRAME_FLAG_DISCONTINUITY (1U << 1)

// Client Hello flags
#define LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY (1U << 0)
#define LRDP_HELLO_FLAG_SWAP_CTRL_CMD       (1U << 1)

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
    uint32_t desiredWidth;   // 0 = keep server current display
    uint32_t desiredHeight;  // 0 = keep server current display
    uint32_t desiredFps;     // e.g., 60
    uint32_t desiredBitrate; // bits per second, 0 = server default
    uint32_t codec;          // LrdpCodec
    uint32_t scaleFactor;    // 1 = 1x, 2 = 2x HiDPI (0 = auto)
} LrdpClientHello;

// LRDP_MSG_SERVER_HELLO (28 bytes)
typedef struct LRDP_PACKED LrdpServerHello {
    uint32_t width;          // Encoded pixel width
    uint32_t height;         // Encoded pixel height
    uint32_t logicalWidth;   // Logical points width (for mouse/UI)
    uint32_t logicalHeight;  // Logical points height
    uint32_t fps;            // Target FPS
    uint32_t codec;          // LrdpCodec
    uint32_t flags;          // Bit 0: using virtual display
} LrdpServerHello;

// LRDP_MSG_VIDEO_FRAME prefix (32 bytes) followed by raw Annex-B NAL units
typedef struct LRDP_PACKED LrdpVideoFrameMeta {
    uint64_t captureTimeUs;  // Server monotonic timestamp when frame was captured (us)
    uint64_t encodeTimeUs;   // Server encode duration (us)
    uint32_t width;          // Pixel width of this frame
    uint32_t height;         // Pixel height of this frame
    uint32_t frameIndex;     // Monotonic frame counter
    uint32_t flags;          // LRDP_FRAME_FLAG_*
} LrdpVideoFrameMeta;

// LRDP_MSG_RESIZE_REQUEST (16 bytes)
typedef struct LRDP_PACKED LrdpResizeRequest {
    uint32_t width;          // Desired pixel width (will be clamped to even)
    uint32_t height;         // Desired pixel height (will be clamped to even)
    uint32_t scaleFactor;    // 1 or 2
    uint32_t fps;            // 60 or 120
} LrdpResizeRequest;

// LRDP_MSG_MOUSE_MOVE (12 bytes)
typedef struct LRDP_PACKED LrdpMouseMove {
    float normX;             // [0.0, 1.0] across active display width
    float normY;             // [0.0, 1.0] across active display height
    uint32_t flags;          // Reserved (0)
} LrdpMouseMove;

// LRDP_MSG_MOUSE_BUTTON (16 bytes)
typedef struct LRDP_PACKED LrdpMouseButtonEvent {
    float normX;             // [0.0, 1.0]
    float normY;             // [0.0, 1.0]
    uint8_t button;          // LrdpMouseButton
    uint8_t down;            // 1 = down, 0 = up
    uint16_t reserved;       // 0
    uint32_t clickCount;     // 0 = auto detect on server, or explicit click count
} LrdpMouseButtonEvent;

// LRDP_MSG_MOUSE_WHEEL (16 bytes)
typedef struct LRDP_PACKED LrdpMouseWheelEvent {
    float normX;             // [0.0, 1.0]
    float normY;             // [0.0, 1.0]
    int32_t deltaX;          // Horizontal wheel units (120 per notch)
    int32_t deltaY;          // Vertical wheel units (120 per notch, + = up)
} LrdpMouseWheelEvent;

// LRDP_MSG_KEY_EVENT (8 bytes)
typedef struct LRDP_PACKED LrdpKeyEvent {
    uint16_t scanCode;       // Windows PS/2 Set-1 scancode
    uint16_t vkCode;         // Windows Virtual-Key code (fallback)
    uint32_t flags;          // LRDP_KEY_FLAG_*
} LrdpKeyEvent;

// LRDP_MSG_PING / LRDP_MSG_PONG (16 bytes)
typedef struct LRDP_PACKED LrdpPingPong {
    uint64_t clientTimeUs;   // Client monotonic timestamp (us)
    uint64_t serverTimeUs;   // Filled by server on PONG (us)
} LrdpPingPong;

#if defined(_MSC_VER)
#pragma pack(pop)
#endif

#ifdef __cplusplus
}
#endif

#endif // LOCAL_RDP_PROTO_H
