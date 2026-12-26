# LocalRDP 系统分层架构与长期维护指南

本项目采用**清晰的软件工程分层与模块化边界**，将平台无关的协议核心、macOS 平台采集/编码/注入层、Windows 平台硬解/渲染层严格解耦，便于长期独立演进与单测回归。

## 1. 整体分层架构

```mermaid
flowchart TB
    subgraph Clients["Windows 客户端层 (100% 原生)"]
        MSTSC["微软自带 mstsc.exe<br/>(零配置直连 :3389)"]
        WinApp["client-windows (C++23)<br/>D3D11 + Media Foundation NVDEC<br/>(:3399 极速直连)"]
    end

    subgraph Core["平台无关协议核心层 (零外部依赖)"]
        Proto["proto/local_rdp_proto.h<br/>极简二进制帧/输入/剪贴板协议"]
        subgraph RDPCore["rdp-core-cpp (C++23 静态库)"]
            Crypto["crypto<br/>MD4/MD5/HMAC/SHA256/RC4"]
            NLA["auth<br/>CredSSP v5-v6 + NTLMv2 + SPNEGO"]
            Wire["protocol<br/>TPKT/X.224/MCS/RDPEGFX(H.265 & H.264)<br/>RDPEDISP/CLIPRDR/RDPSND/Unicode"]
            Session["session<br/>RdpSession 状态机 + 流控窗口"]
            CAPI["c_api (rdp_server_c.h)<br/>稳定 C ABI 边界"]
            Crypto --> NLA --> Session
            Wire --> Session --> CAPI
        end
    end

    subgraph MacHost["macOS 服务端层 (server-macos: Swift + ObjC)"]
        Bridge["ObjCBridge 平台桥接层<br/>VirtualDisplayManager (CGVirtualDisplay)<br/>RDPTlsServer (Security.framework TLS 1.2)"]
        App["LocalRDPServer 业务编排层<br/>Config.swift (JSON 配置/画质档位)<br/>ScreenCapturer (ScreenCaptureKit 视音频)<br/>VideoEncoder (VideoToolbox H.265/H.264)<br/>InputInjector (CGEvent + 中文 IME + 快捷键)<br/>ClipboardSync + NetworkServer"]
    end

    MSTSC -- "TLS 1.2 + NLA/CredSSP (:3389)" --> Bridge
    WinApp -- "TCP_NODELAY (:3399)" --> App
    Bridge --> CAPI
    App --> Bridge
    WinApp -.共用协议头.-> Proto
    App -.共用协议头.-> Proto
```

## 2. 模块职责与解耦原则

### 2.1 `rdp-core-cpp/`（纯 C++23 协议引擎）
* **零平台依赖、零第三方库**：同时在 Windows (MSVC C++23) 与 macOS (Apple Clang C++23) 下编译。
* **依赖倒置**：`RdpSession` 不直接操作 Socket、TLS 或 macOS API，而是通过 `RdpTransport`（`readExact` / `writeAll` / `upgradeToTls`）与 `RdpSessionCallbacks` 注入传输层与宿主能力。
* **稳定 C ABI (`include/rdp_server_c.h`)**：对外只暴露纯 C 接口，使 Swift/ObjC 侧无需处理 C++ ABI 细节，也方便未来接入 Linux/Rust 等其他宿主。
* **独立单测 (`tests/test_rdp_protocol.cpp`)**：覆盖 RFC 密码学测试向量、中文 UTF-16LE 与 Unicode 输入、H.265/HEVC420 协商封包、CLIPRDR 剪贴板及完整内存回环握手。

### 2.2 `server-macos/`（macOS 原生宿主）
* **配置层 (`Config.swift`)**：加载 `~/code/local-rdp/rdp_config.json`，支持 `smooth` / `sharp` / `compact` 预设档位以及码率、帧率、编解码器（`auto`/`hevc`/`h264`）、音频、中文快捷键映射等完整配置，并支持命令行覆盖。
* **虚拟显示层 (`ObjCBridge/VirtualDisplayManager.m`)**：封装私有 `CGVirtualDisplay` 与 `IOPMAssertion` 防休眠，支持无头（拔掉 HDMI）动态创建与按客户端分辨率/DPI 自适应调整。
* **采集层 (`ScreenCapturer.swift`)**：`ScreenCaptureKit` 零拷贝 NV12 视频采集 + macOS 13+ 系统音频 48kHz 立体声采集；保留最近一帧用于新连接瞬发 IDR。
* **编码层 (`VideoEncoder.swift`)**：`VideoToolbox` 硬件编码，支持运行时在 **H.265/HEVC** 与 **H.264/AVC** 之间按客户端协商结果无缝切换，开启低延迟码控（含 `-12902` 自动回退）与零 B 帧。
* **输入与中文优化层 (`InputInjector.swift` + `KeyCodeMap.swift`)**：
  * 完整 PS/2 扫描码映射、拖拽、双/三击、横纵滚轮、断开自动释放防卡键；
  * **中文输入法优化**：原生支持 `FASTPATH_INPUT_EVENT_UNICODE` UTF-16 注入（含代理对 Emoji/扩展汉字），并支持智能 `Ctrl+C/V/X/A/Z/S/F/W/T` → `Cmd` 映射且**保留 `Ctrl+Space` 用于输入法切换**。
* **TLS 桥接层 (`ObjCBridge/RDPTlsServer.m`)**：基于系统原生 `Security.framework` 实现 TLS 1.2 并提取证书 DER 公钥用于 CredSSP 绑定。

### 2.3 `client-windows/`（Windows 原生 C++23 客户端）
* `NetClient`：Winsock2 `TCP_NODELAY` + 4MB 缓冲区收发线程；
* `H264Decoder`：Media Foundation + `IMFDXGIDeviceManager`（RTX 5080 D3D11 DXVA/NVDEC 零拷贝硬解 + `CODECAPI_AVLowLatencyMode`）；
* `D3D11Renderer`：Flip-Discard + Allow-Tearing 低延迟渲染 + HLSL BT.709 NV12→RGB 着色器 + 等比视口鼠标坐标反算。

## 3. 长期维护扩展点
* **新增音频压缩（Opus）**：在 `rdp-core-cpp` 的 `RDPSND` 协商中增加 `0x704F` 格式项即可，无需改动 `ScreenCapturer`。
* **Windows 客户端升级 HEVC 解码**：在 `client-windows/src/H264Decoder.cpp` 中按 `ServerHello.codec` 切换 `MFVideoFormat_HEVC`。
* **换网线直连（2.5G / 10G）**：只需把 `rdp_config.json` 中 `defaultBitrateMbps` 调高至 `100`–`200` 或 `profile` 改为 `"sharp"`，代码零改动。
