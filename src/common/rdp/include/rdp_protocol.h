#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lrdp::rdp {

// Constants matching MS-RDPBCGR / MS-RDPEGFX / MS-RDPECLIP / MS-RDPEA
constexpr uint16_t kServerChannel   = 1001;
constexpr uint16_t kUserChannel     = 1002;
constexpr uint16_t kIoChannel       = 1003;
constexpr uint32_t kShareId         = 0x00010000;
constexpr size_t   kVcChunk         = 1600;
constexpr uint16_t kDvcMaxVersion   = 2;
constexpr uint8_t  kGfxChannelId    = 1;
constexpr uint8_t  kDispChannelId   = 2;

constexpr uint32_t kProtocolRdp      = 0x00000000;
constexpr uint32_t kProtocolSsl      = 0x00000001;
constexpr uint32_t kProtocolHybrid   = 0x00000002;
constexpr uint32_t kProtocolHybridEx = 0x00000008;

enum class VideoCodec : uint16_t {
    H264_AVC420  = 0x000B,
    HEVC_420     = 0x0010,
};

struct ClientData {
    uint32_t protocolVersion = 0;
    uint32_t clientBuild = 0;
    int width = 0;
    int height = 0;
    int scalePercent = 100;
    std::vector<std::string> channels;
    uint16_t dvcChannel = 0;
    uint16_t clipboardChannel = 0;
    uint16_t audioChannel = 0;
    bool gfxSupported = false;
};

struct ClientInfo {
    std::string domain;
    std::string username;
    std::string password;
};

struct ClientCapabilities {
    uint16_t osMajor = 0;
    uint16_t osMinor = 0;
    int desktopW = 0;
    int desktopH = 0;
    bool desktopResize = false;
    bool fastPathOutput = false;
    bool longCredentials = false;
};

struct GfxCapNegotiated {
    uint32_t version = 0;
    uint32_t flags = 0;
    VideoCodec codec = VideoCodec::H264_AVC420;
    bool hevcFrameAttributes = false;
};

struct DisplayLayoutRequest {
    uint32_t width = 0;
    uint32_t height = 0;
    int scalePercent = 100;
};

struct InputEvent {
    enum class Kind {
        Key,
        Unicode,
        MouseMove,
        MouseButton,
        MouseWheel,
    };
    Kind kind = Kind::Key;
    uint16_t scanCode = 0;
    uint16_t unicodeUnit = 0; // UTF-16 code unit (for Chinese IME / Unicode input)
    bool extended = false;
    bool down = false;
    float normX = 0.0f;
    float normY = 0.0f;
    uint8_t button = 0; // 0=L, 1=R, 2=M, 3=X1, 4=X2
    int32_t deltaX = 0;
    int32_t deltaY = 0;
};

// Low-level wire helpers (little/big endian, BER, PER, TPKT, MCS)
void appendU16LE(std::vector<uint8_t>& out, uint16_t v);
void appendU32LE(std::vector<uint8_t>& out, uint32_t v);
void appendU16BE(std::vector<uint8_t>& out, uint16_t v);
[[nodiscard]] uint16_t readU16LE(const uint8_t* p);
[[nodiscard]] uint32_t readU32LE(const uint8_t* p);
[[nodiscard]] uint16_t readU16BE(const uint8_t* p);

[[nodiscard]] std::vector<uint8_t> makeTpkt(std::span<const uint8_t> payload);
[[nodiscard]] std::vector<uint8_t> makePerLength(size_t n);
[[nodiscard]] bool takePerLength(const uint8_t*& p, size_t& rem, size_t& outLen);
[[nodiscard]] std::vector<uint8_t> makeBerValue(std::span<const uint8_t> tag, std::span<const uint8_t> payload);
[[nodiscard]] std::vector<uint8_t> makeBerInt(int value);
[[nodiscard]] bool takeBer(const uint8_t*& p, size_t& rem, const uint8_t* tag, size_t tagLen,
                           const uint8_t*& valOut, size_t& valLenOut);

// UTF-8 <-> UTF-16LE (full BMP + supplementary plane / Chinese & emoji safe)
[[nodiscard]] std::vector<uint8_t> utf8ToUtf16LeBytes(std::string_view utf8);
[[nodiscard]] std::string utf16LeBytesToUtf8(std::span<const uint8_t> utf16le);

// X.224 Negotiation
[[nodiscard]] bool parseX224ConnectionRequest(const uint8_t* data, size_t len, uint32_t& requestedProtocols);
[[nodiscard]] uint32_t selectSecurityProtocol(uint32_t requested, bool allowNla);
[[nodiscard]] std::vector<uint8_t> buildX224ConnectionConfirm(uint32_t selectedProtocol, bool failure = false);

// MCS Connect-Initial / Response & Data PDUs
[[nodiscard]] bool parseMcsConnectInitial(const uint8_t* data, size_t len, ClientData& out, std::string& err);
[[nodiscard]] std::vector<uint8_t> buildMcsConnectResponse(const ClientData& client, uint32_t requestedProtocols);
[[nodiscard]] std::vector<uint8_t> buildMcsAttachUserConfirm();
[[nodiscard]] std::vector<uint8_t> buildMcsChannelJoinConfirm(uint16_t channelId);
[[nodiscard]] std::vector<uint8_t> buildMcsSendDataIndication(uint16_t channelId, const uint8_t* payload, size_t len);
[[nodiscard]] bool parseMcsSendDataRequest(const uint8_t* data, size_t len, uint16_t& channelId,
                                           const uint8_t*& payloadOut, size_t& payloadLenOut);

// RDPBCGR Activation, Licensing & Cursor
[[nodiscard]] bool parseClientInfoPdu(const uint8_t* data, size_t len, ClientInfo& out, std::string& err);
[[nodiscard]] std::vector<uint8_t> buildLicenseValidClientPdu();
[[nodiscard]] std::vector<uint8_t> buildDemandActivePdu(int width, int height, std::string_view serverName = "LocalRDP");
[[nodiscard]] bool parseConfirmActivePdu(const uint8_t* data, size_t len, ClientCapabilities& out, std::string& err);
[[nodiscard]] std::vector<uint8_t> buildShareDataPdu(uint8_t pduType2, std::span<const uint8_t> body);
[[nodiscard]] std::vector<uint8_t> buildSynchronizePdu();
[[nodiscard]] std::vector<uint8_t> buildControlCooperatePdu();
[[nodiscard]] std::vector<uint8_t> buildControlGrantedPdu();
[[nodiscard]] std::vector<uint8_t> buildFontMapPdu();
[[nodiscard]] std::vector<uint8_t> buildLogonInfoPdu(std::string_view domain, std::string_view username,
                                                     uint32_t sessionId, bool longCredentials);
[[nodiscard]] std::vector<uint8_t> buildSystemPointerPdu(bool hidden);

// Static Virtual Channel chunking & DRDYNVC (MS-RDPEDYC)
[[nodiscard]] std::vector<std::vector<uint8_t>> buildStaticVcPackets(uint16_t channelId, const uint8_t* data, size_t len);
[[nodiscard]] std::vector<uint8_t> buildDvcCapabilitiesRequest(uint16_t version);
[[nodiscard]] std::vector<uint8_t> buildDvcCreateRequest(uint8_t dvcChannelId, std::string_view channelName);
[[nodiscard]] std::vector<std::vector<uint8_t>> buildDvcDataMessages(uint8_t dvcChannelId, const uint8_t* data, size_t len);

// MS-RDPEGFX (Graphics Pipeline: H.265 HEVC420 + H.264 AVC420)
[[nodiscard]] bool parseGfxCapsAdvertise(const uint8_t* body, size_t len, std::string_view codecPreference,
                                         GfxCapNegotiated& out, std::string& err);
[[nodiscard]] std::vector<uint8_t> buildGfxCapsConfirm(uint32_t version, uint32_t flags);
[[nodiscard]] std::vector<uint8_t> segmentGfxUncompressed(const uint8_t* pdu, size_t len);
[[nodiscard]] std::vector<uint8_t> buildGfxResetAndSurface(uint16_t surfaceId, int width, int height, bool deleteExisting = false);
[[nodiscard]] std::vector<uint8_t> buildGfxAvc420Frame(uint16_t surfaceId, uint32_t frameId, int width, int height,
                                                       const uint8_t* annexB, size_t annexBLen, uint8_t quant = 22);
[[nodiscard]] std::vector<uint8_t> buildGfxHevc420Frame(uint16_t surfaceId, uint32_t frameId, int width, int height,
                                                        const uint8_t* annexB, size_t annexBLen, bool isKeyFrame,
                                                        bool includeFrameAttributes, uint8_t quant = 22);

// MS-RDPEDISP (Dynamic Display Control)
[[nodiscard]] std::vector<uint8_t> buildDisplayControlCaps(uint32_t maxMonitors = 1, uint32_t maxWidth = 8192, uint32_t maxHeight = 8192);
[[nodiscard]] bool parseDisplayControlMonitorLayout(const uint8_t* data, size_t len, DisplayLayoutRequest& out);

// MS-RDPECLIP (CLIPRDR Bidirectional Unicode Clipboard)
[[nodiscard]] std::vector<uint8_t> buildClipCapsPdu();
[[nodiscard]] std::vector<uint8_t> buildClipMonitorReadyPdu();
[[nodiscard]] std::vector<uint8_t> buildClipFormatListUnicodePdu(bool longNames);
[[nodiscard]] std::vector<uint8_t> buildClipFormatListResponsePdu(bool ok);
[[nodiscard]] std::vector<uint8_t> buildClipFormatDataRequestPdu(uint32_t formatId);
[[nodiscard]] std::vector<uint8_t> buildClipFormatDataResponsePdu(bool ok, std::span<const uint8_t> data);

// MS-RDPEA (RDPSND 48kHz Stereo 16-bit PCM Audio)
[[nodiscard]] std::vector<uint8_t> buildRdpsndServerFormatsPdu();
[[nodiscard]] std::vector<uint8_t> buildRdpsndTrainingPdu(uint16_t timestamp);
[[nodiscard]] std::vector<uint8_t> buildRdpsndWave2Pdu(uint16_t timestamp, uint16_t formatIndex, uint8_t blockNo,
                                                       uint32_t audioTimeStamp, std::span<const uint8_t> pcmData);

// Fast-Path & Slow-Path Input parsing (including Unicode IME events)
[[nodiscard]] bool parseFastPathInput(const uint8_t* data, size_t len, int desktopW, int desktopH, std::vector<InputEvent>& outEvents);
[[nodiscard]] bool parseSlowPathInput(const uint8_t* data, size_t len, int desktopW, int desktopH, std::vector<InputEvent>& outEvents);

} // namespace lrdp::rdp
