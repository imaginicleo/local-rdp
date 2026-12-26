#include "rdp_server_c.h"
#include "rdp_session.h"
#include <memory>

struct LrdpRdpSessionHandle {
    std::unique_ptr<lrdp::rdp::RdpSession> session;
};

LrdpRdpSessionHandle* lrdp_rdp_session_create(const LrdpRdpCallbacks* c, const LrdpRdpSessionOptions* opts) {
    if (!c) return nullptr;
    LrdpRdpCallbacks copy = *c;

    lrdp::rdp::RdpSessionConfig cfg;
    if (opts) {
        if (opts->username) cfg.username = opts->username;
        if (opts->password) cfg.password = opts->password;
        if (opts->codecPreference && opts->codecPreference[0]) cfg.codecPreference = opts->codecPreference;
        if (opts->quant >= 10 && opts->quant <= 45) cfg.quant = opts->quant;
        if (opts->maxInFlightFrames >= 2) cfg.maxInFlightFrames = opts->maxInFlightFrames;
        cfg.hideClientCursor = (opts->hideClientCursor != 0);
        if (opts->serverCertDer && opts->serverCertDerLen > 0) {
            cfg.serverCertDer.assign(opts->serverCertDer, opts->serverCertDer + opts->serverCertDerLen);
        }
    }

    lrdp::rdp::RdpTransport tr;
    tr.readExact = [copy](uint8_t* dst, size_t len) -> bool {
        return copy.readExact && copy.readExact(copy.userData, dst, len) != 0;
    };
    tr.writeAll = [copy](const uint8_t* src, size_t len) -> bool {
        return copy.writeAll && copy.writeAll(copy.userData, src, len) != 0;
    };
    tr.upgradeToTls = [copy]() -> bool {
        return copy.upgradeToTls && copy.upgradeToTls(copy.userData) != 0;
    };
    tr.close = [copy]() {
        if (copy.closeConn) copy.closeConn(copy.userData);
    };

    lrdp::rdp::RdpSessionCallbacks cbs;
    cbs.verifyCredentials = [copy](const std::string& u, const std::string& p) -> bool {
        if (!copy.verifyCredentials) return true;
        return copy.verifyCredentials(copy.userData, u.c_str(), p.c_str()) != 0;
    };
    cbs.onSessionReady = [copy](int w, int h, int s, lrdp::rdp::VideoCodec codec) {
        int cId = (codec == lrdp::rdp::VideoCodec::HEVC_420) ? LRDP_RDP_CODEC_HEVC : LRDP_RDP_CODEC_H264;
        if (copy.onSessionReady) copy.onSessionReady(copy.userData, w, h, s, cId);
    };
    cbs.onResizeRequest = [copy](int w, int h, int s) {
        if (copy.onResizeRequest) copy.onResizeRequest(copy.userData, w, h, s);
    };
    cbs.onInputEvent = [copy](const lrdp::rdp::InputEvent& ev) {
        using K = lrdp::rdp::InputEvent::Kind;
        switch (ev.kind) {
        case K::Key:
            if (copy.onKeyEvent) copy.onKeyEvent(copy.userData, ev.scanCode, ev.extended ? 1 : 0, ev.down ? 1 : 0);
            break;
        case K::Unicode:
            if (copy.onUnicodeEvent) copy.onUnicodeEvent(copy.userData, ev.unicodeUnit, ev.down ? 1 : 0);
            break;
        case K::MouseMove:
            if (copy.onMouseMove) copy.onMouseMove(copy.userData, ev.normX, ev.normY);
            break;
        case K::MouseButton:
            if (copy.onMouseButton) copy.onMouseButton(copy.userData, ev.normX, ev.normY, ev.button, ev.down ? 1 : 0);
            break;
        case K::MouseWheel:
            if (copy.onMouseWheel) copy.onMouseWheel(copy.userData, ev.normX, ev.normY, ev.deltaX, ev.deltaY);
            break;
        }
    };
    cbs.onClipboardText = [copy](const std::string& utf8) {
        if (copy.onClipboardText) copy.onClipboardText(copy.userData, utf8.c_str());
    };
    cbs.onRequestKeyframe = [copy]() {
        if (copy.onRequestKeyframe) copy.onRequestKeyframe(copy.userData);
    };
    cbs.onLog = [copy](const std::string& msg) {
        if (copy.onLog) copy.onLog(copy.userData, msg.c_str());
    };

    auto* h = new LrdpRdpSessionHandle();
    h->session = std::make_unique<lrdp::rdp::RdpSession>(std::move(tr), std::move(cbs), std::move(cfg));
    return h;
}

void lrdp_rdp_session_destroy(LrdpRdpSessionHandle* handle) {
    delete handle;
}

int lrdp_rdp_session_run(LrdpRdpSessionHandle* handle) {
    if (!handle || !handle->session) return 0;
    return handle->session->run() ? 1 : 0;
}

int lrdp_rdp_session_push_video(LrdpRdpSessionHandle* handle, const uint8_t* annexB, size_t len,
                                int width, int height, int isKeyFrame, int codec) {
    if (!handle || !handle->session) return 0;
    auto c = (codec == LRDP_RDP_CODEC_HEVC) ? lrdp::rdp::VideoCodec::HEVC_420 : lrdp::rdp::VideoCodec::H264_AVC420;
    return handle->session->pushVideoFrame(annexB, len, width, height, isKeyFrame != 0, c) ? 1 : 0;
}

int lrdp_rdp_session_push_clipboard(LrdpRdpSessionHandle* handle, const char* utf8Text) {
    if (!handle || !handle->session || !utf8Text) return 0;
    return handle->session->pushClipboardText(utf8Text) ? 1 : 0;
}

int lrdp_rdp_session_push_audio_pcm(LrdpRdpSessionHandle* handle, const uint8_t* pcmData, size_t len) {
    if (!handle || !handle->session) return 0;
    return handle->session->pushAudioPcm(pcmData, len) ? 1 : 0;
}

int lrdp_rdp_session_is_ready(LrdpRdpSessionHandle* handle) {
    if (!handle || !handle->session) return 0;
    return handle->session->isReady() ? 1 : 0;
}

int lrdp_rdp_session_is_audio_ready(LrdpRdpSessionHandle* handle) {
    if (!handle || !handle->session) return 0;
    return handle->session->isAudioReady() ? 1 : 0;
}

int lrdp_rdp_session_negotiated_codec(LrdpRdpSessionHandle* handle) {
    if (!handle || !handle->session) return LRDP_RDP_CODEC_H264;
    return (handle->session->negotiatedCodec() == lrdp::rdp::VideoCodec::HEVC_420) ? LRDP_RDP_CODEC_HEVC : LRDP_RDP_CODEC_H264;
}

void lrdp_rdp_session_stop(LrdpRdpSessionHandle* handle) {
    if (handle && handle->session) handle->session->stop();
}
