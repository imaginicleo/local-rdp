#ifndef LRDP_BASE_C_H
#define LRDP_BASE_C_H

#include <stdint.h>
#include "local_rdp_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #if defined(LRDP_BASE_EXPORTS)
    #define LRDP_API __declspec(dllexport)
  #else
    #define LRDP_API __declspec(dllimport)
  #endif
#else
  #define LRDP_API __attribute__((visibility("default")))
#endif

#define LRDP_CAPI_VERSION 1U

typedef struct LrdpViewer* LrdpViewerHandle;
typedef struct LrdpHost*   LrdpHostHandle;

typedef struct LrdpViewerStats {
    uint32_t structSize;
    uint32_t connected;
    uint32_t streamWidth;
    uint32_t streamHeight;
    uint32_t activeFps;
    uint32_t codec;          // LrdpCodec
    uint32_t hwAccelerated;  // 1 = DXVA/NVDEC
    double   measuredFps;
    double   bitrateMbps;
    double   rttMs;
    double   encodeMs;
    double   decodeMs;
    uint64_t totalDecodedFrames;
} LrdpViewerStats;

typedef struct LrdpHostStats {
    uint32_t structSize;
    uint32_t running;
    uint32_t hasClient;
    uint32_t captureWidth;
    uint32_t captureHeight;
    uint32_t activeCodec;    // LrdpCodec
    double   measuredFps;
    double   bitrateMbps;
    double   encodeMs;
    uint64_t totalEncodedFrames;
} LrdpHostStats;

// ==================== Viewer (Client) C ABI ====================
LRDP_API LrdpViewerHandle lrdp_viewer_create(void);
LRDP_API void             lrdp_viewer_destroy(LrdpViewerHandle h);

LRDP_API int  lrdp_viewer_attach_hwnd(LrdpViewerHandle h, void* hwnd, uint32_t width, uint32_t height);
LRDP_API int  lrdp_viewer_attach_swapchain_panel(LrdpViewerHandle h, void* swapChainPanelIUnknown, uint32_t width, uint32_t height, float scaleX, float scaleY);
LRDP_API void lrdp_viewer_set_composition_scale(LrdpViewerHandle h, float scaleX, float scaleY);
LRDP_API void lrdp_viewer_resize_viewport(LrdpViewerHandle h, uint32_t width, uint32_t height);

LRDP_API int  lrdp_viewer_connect(LrdpViewerHandle h,
                                  const char* host,
                                  uint16_t port,
                                  uint32_t width,
                                  uint32_t height,
                                  uint32_t fps,
                                  uint32_t bitrateBps,
                                  uint32_t codec,
                                  uint32_t scalePct,
                                  int enableAudio,
                                  int localCursor);
LRDP_API void lrdp_viewer_disconnect(LrdpViewerHandle h);

LRDP_API void lrdp_viewer_send_mouse_move(LrdpViewerHandle h, float normX, float normY);
LRDP_API void lrdp_viewer_send_mouse_button(LrdpViewerHandle h, float normX, float normY, uint8_t button, int down);
LRDP_API void lrdp_viewer_send_mouse_wheel(LrdpViewerHandle h, float normX, float normY, int32_t dx, int32_t dy);
LRDP_API void lrdp_viewer_send_key(LrdpViewerHandle h, uint16_t scanCode, uint16_t vkCode, uint32_t flags);
LRDP_API void lrdp_viewer_send_unicode(LrdpViewerHandle h, uint16_t utf16Unit, int down);
LRDP_API void lrdp_viewer_set_cursor_mode(LrdpViewerHandle h, int showServerCursor);
LRDP_API void lrdp_viewer_request_resize(LrdpViewerHandle h, uint32_t width, uint32_t height, uint32_t scalePct, uint32_t fps);
LRDP_API void lrdp_viewer_set_sharpness(LrdpViewerHandle h, float amount);
LRDP_API void lrdp_viewer_send_clipboard(LrdpViewerHandle h, const char* utf8Text);
LRDP_API int  lrdp_viewer_get_stats(LrdpViewerHandle h, LrdpViewerStats* outStats);

// ==================== Host (Server: Mac -> Windows) C ABI ====================
LRDP_API LrdpHostHandle lrdp_host_create(void);
LRDP_API void           lrdp_host_destroy(LrdpHostHandle h);

LRDP_API int  lrdp_host_start(LrdpHostHandle h,
                              uint16_t port,
                              uint32_t outputIndex,
                              uint32_t fps,
                              uint32_t bitrateBps,
                              uint32_t preferredCodec,
                              int enableAudio);
LRDP_API void lrdp_host_stop(LrdpHostHandle h);
LRDP_API int  lrdp_host_get_stats(LrdpHostHandle h, LrdpHostStats* outStats);

#ifdef __cplusplus
}
#endif

#endif // LRDP_BASE_C_H
