#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "rdp_protocol.h"

namespace lrdp::rdp {

struct RdpSessionConfig {
    std::string username;          // Non-empty enables NLA/CredSSP (PROTOCOL_HYBRID_EX/HYBRID)
    std::string password;
    std::string codecPreference = "auto"; // "auto" (prefers HEVC420 -> AVC420), "hevc", "h264"
    uint8_t quant = 22;            // 18 (sharp) .. 30 (compact)
    uint32_t maxInFlightFrames = 8;
    bool hideClientCursor = false; // false = 0ms local Windows cursor; true = server-rendered cursor
    std::vector<uint8_t> serverCertDer; // DER-encoded TLS certificate for CredSSP pubKeyAuth binding
};

struct RdpTransport {
    std::function<bool(uint8_t* dst, size_t len)> readExact;
    std::function<bool(const uint8_t* src, size_t len)> writeAll;
    std::function<bool()> upgradeToTls;
    std::function<void()> close;
};

struct RdpSessionCallbacks {
    std::function<bool(const std::string& username, const std::string& password)> verifyCredentials;
    std::function<void(int width, int height, int scalePercent, VideoCodec codec)> onSessionReady;
    std::function<void(int width, int height, int scalePercent)> onResizeRequest;
    std::function<void(const InputEvent& ev)> onInputEvent;
    std::function<void(const std::string& utf8Text)> onClipboardText;
    std::function<void()> onRequestKeyframe;
    std::function<void(const std::string& msg)> onLog;
};

class RdpSession {
public:
    RdpSession(RdpTransport transport, RdpSessionCallbacks callbacks, RdpSessionConfig config = {});

    bool run();

    /// Thread-safe: pushes an H.264 or HEVC Annex-B access unit matching the negotiated codec.
    bool pushVideoFrame(const uint8_t* annexB, size_t len, int width, int height, bool isKeyFrame, VideoCodec codec);

    /// Backward-compatible H.264 helper.
    bool pushH264Frame(const uint8_t* annexB, size_t len, int width, int height, bool isKeyFrame) {
        return pushVideoFrame(annexB, len, width, height, isKeyFrame, VideoCodec::H264_AVC420);
    }

    /// Thread-safe: announces local Mac clipboard text to the RDP client (CLIPRDR).
    bool pushClipboardText(const std::string& utf8Text);

    /// Thread-safe: pushes 48kHz stereo 16-bit PCM audio to the RDP client (RDPSND).
    bool pushAudioPcm(const uint8_t* pcmData, size_t len);

    bool isReady() const { return ready_.load(); }
    bool isAudioReady() const { return audioReady_.load(); }
    VideoCodec negotiatedCodec() const { return negotiatedCodec_.load(); }
    void stop();

private:
    bool readPacket(std::vector<uint8_t>& out, bool& isFastPath);
    bool writePacket(const std::vector<uint8_t>& pkt);
    bool sendMcs(uint16_t channelId, const std::vector<uint8_t>& payload);
    bool sendStaticVc(uint16_t channelId, const std::vector<uint8_t>& payload);
    bool sendGfxPdu(const std::vector<uint8_t>& gfxPdu);
    bool handleShareControl(const uint8_t* data, size_t len);
    bool handleStaticDvc(const uint8_t* data, size_t len);
    bool handleDvcMessage(const uint8_t* data, size_t len);
    bool handleGfxMessage(const uint8_t* data, size_t len);
    bool handleDispMessage(const uint8_t* data, size_t len);
    bool handleClipVc(const uint8_t* data, size_t len);
    bool handleClipMessage(const uint8_t* data, size_t len);
    bool handleAudioVc(const uint8_t* data, size_t len);
    bool handleAudioMessage(const uint8_t* data, size_t len);
    void log(const std::string& msg);

    RdpTransport transport_;
    RdpSessionCallbacks cbs_;
    RdpSessionConfig cfg_;

    std::mutex writeMutex_;
    std::mutex gfxMutex_;
    std::mutex clipMutex_;
    std::mutex audioMutex_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> audioReady_{false};
    std::atomic<bool> stopped_{false};
    std::atomic<VideoCodec> negotiatedCodec_{VideoCodec::H264_AVC420};

    ClientData clientData_{};
    std::string logonUser_;
    std::string logonDomain_;
    bool longCredentials_ = false;
    bool activated_ = false;
    bool dvcCapsSent_ = false;
    bool gfxCreated_ = false;
    bool gfxOpen_ = false;
    bool dispCreated_ = false;
    bool dispOpen_ = false;
    bool hevcFrameAttributes_ = false;

    // Static VC & DVC reassembly buffers
    std::vector<uint8_t> vcBuf_;
    size_t vcTotal_ = 0;
    std::vector<uint8_t> gfxDvcBuf_;
    size_t gfxDvcTotal_ = 0;
    std::vector<uint8_t> dispDvcBuf_;
    size_t dispDvcTotal_ = 0;

    // CLIPRDR state
    std::vector<uint8_t> clipBuf_;
    size_t clipTotal_ = 0;
    bool clipPeerReady_ = false;
    bool clipLongNames_ = true;
    std::string localClipboardUtf8_;

    // RDPSND state
    std::vector<uint8_t> audioBuf_;
    size_t audioTotal_ = 0;
    uint16_t audioVersion_ = 8;
    uint16_t audioPcmFormatIdx_ = 0;
    uint16_t audioTrainStamp_ = 0;
    uint8_t audioNextBlock_ = 0;

    // Graphics pipeline state
    int activeSurfaceW_ = 0;
    int activeSurfaceH_ = 0;
    bool gotFirstKeyframe_ = false;
    uint32_t nextFrameId_ = 1;
    std::atomic<uint32_t> sentFrameId_{0};
    std::atomic<uint32_t> ackedFrameId_{0};
};

} // namespace lrdp::rdp
