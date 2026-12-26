# LocalRDP — macOS 原生双协议远程桌面服务端 + Windows 原生高刷客户端

基于原生 **C++23 / Objective-C / Swift** 构建的 macOS ↔ Windows 低延迟远程桌面工具，支持**拔掉显示器无头运行（`CGVirtualDisplay`）**，同时内置**标准微软 RDP（`:3389`）**与**自研高刷低延迟私有协议 v2（`:3399`）**两套协议。

架构与分层设计详见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

---

## 核心特性

### 1. 自研高刷低延迟协议 v2（端口 `3399`，配套 Windows 原生客户端）
* **4K @ 160Hz（最高 240Hz）+ H.265 / HEVC 10-bit (Main10 / P010)**：macOS 端走 `ScreenCaptureKit` + `VideoToolbox` 低延迟硬编，Windows 端走 Media Foundation D3D11 DXVA 零拷贝硬解 + `ALLOW_TEARING` 零 VSync 延迟呈现（同时支持 HEVC 8-bit 与 H.264 回退）。
* **画质与非整数缩放优化**：支持 2K/4K 伪 Retina HiDPI 超采样、1:1 点对点亮度采样与内置 **FidelityFX CAS（对比度自适应锐化）**，显著改善 4K 150% 缩放下的文字锐度。
* **完整交互与音频**：48kHz 立体声 WASAPI 低延迟音频回传、中文 IME Unicode 直注、双向 UTF-8 剪贴板、智能 `Ctrl→Cmd` 映射（保留 `Ctrl+Space` 切输入法）、与 Windows 手感对齐的滚轮速度（可配置）。
* **全屏悬浮 TopBar 与多屏自适应**：拖动窗口到任意显示器按 `F11` 自动适配该屏物理分辨率与刷新率；顶部悬停条支持 **0ms 本地光标 / Mac 光标无缝热切**、`Keys: Mac/Win` 键位接管开关（透传 `Alt+Tab` / `Win` 键的同时保留本地逃生热键）、一键发 `F11`、实时切换 HiDPI 档位。

### 2. 标准微软 RDP 协议（端口 `3389`，`mstsc.exe` 免装客户端直连）
* 纯 **C++23** 独立实现的 RDP 服务端核心（`rdp-core-cpp/`，零外部依赖），支持 **NLA / CredSSP v5–v6 + NTLMv2** 及 TLS 1.2 回退。
* 支持 **MS-RDPEGFX（H.265/HEVC420 & H.264/AVC420）**、**MS-RDPEDISP** 动态改分辨率、**CLIPRDR** 双向中文剪贴板、**RDPSND** 48kHz 立体声音频、Fast-Path 与中文 IME Unicode 注入。

### 3. 可配置参数（`~/code/local-rdp/rdp_config.json`）
首次启动自动生成配置文件，支持按需调整：`profile`（`smooth` / `sharp` / `compact`）、`codec`（`auto` / `hevc` / `h264`）、`defaultBitrateMbps`、`defaultFps`、`quant`、`enableHiDPI`、`hidpiScalePercent`、`scrollPixelsPerNotch`、`enableAudio`、`autoShortcutMapping`、`rdpUsername` / `rdpPassword` 等。

---

## 环境、硬件与系统要求

* **服务端（macOS）**
  * **系统**：macOS 13 及以上（依赖 `ScreenCaptureKit` 视音频采集、`VideoToolbox` 硬件编码与私有 `CGVirtualDisplay` 无头虚拟屏）。
  * **编解码能力**：支持 **H.265 / HEVC（含 10-bit Main10）** 或 **H.264** 硬件编码（推荐 Apple Silicon 机型以获得 4K 高刷实时硬编能力）。
  * **系统权限**：需在「系统设置 → 隐私与安全性」中授予应用 **录屏与系统录音** 及 **辅助功能** 权限。
  * **编译工具链**：Xcode Command Line Tools（Swift 5.9+ 与支持 C++23 的 Apple Clang）。
* **客户端（Windows）**
  * **系统**：Windows 10 / 11（64 位），支持 Per-Monitor DPI v2 与 WASAPI 共享音频渲染。
  * **显卡与编解码器**：支持 **Direct3D 11.1+ / DXGI Flip-Model (`ALLOW_TEARING`)** 及 **DXVA 硬件解码（HEVC 10-bit P010 / HEVC 8-bit / H.264）** 的独立或集成显卡。
  * **HEVC 扩展**：使用自研客户端的 `hevc10` / `hevc` 模式需系统已安装 **Microsoft HEVC 视频扩展**；未安装时可通过 `-Codec h264` 回退至 Windows 内置 H.264 硬解。
  * **显示器**：支持任意 60Hz–240Hz 显示器与多屏混合 DPI（高刷体验取决于本机显示器刷新率）。
  * **编译工具链**：CMake 3.20+ 与 Visual Studio 2022（MSVC C++23）+ Windows 10/11 SDK。
* **网络条件**
  * 面向局域网 / 网线直连低延迟场景（不建议直接裸奔公网）：1080p/2K@60Hz 需千兆以太网；**4K@120–160Hz 高码率（120–300 Mbps）推荐使用 2.5GbE 及以上有线直连**。

---

## 快速上手

### 方式一：自研高刷低延迟客户端（端口 `3399`，推荐 4K 高刷 / 网线直连）
```powershell
# 自动识别当前显示器分辨率与刷新率，以 HEVC 10-bit @ 200Mbps 全屏连接
.\scripts\start_client.ps1 -HostAddr <your-mac-ip> -Fullscreen

# 若客户端未安装 HEVC 视频扩展，可指定 H.264
.\scripts\start_client.ps1 -HostAddr <your-mac-ip> -Codec h264 -Fullscreen
```

**常用快捷键**：
* `F11` / `Ctrl+Alt+F`：进入/退出无边框全屏（自动适配当前屏幕分辨率与刷新率）
* `Ctrl+Alt+C`：无缝切换 **0ms 本地光标** / **Mac 原生光标**
* `Ctrl+Alt+H`：实时循环切换 HiDPI 缩放（`100% / 125% / 150% / 200%`）
* `Ctrl+Alt+S`：实时切换 FidelityFX CAS 锐化强度（`0.45 / 0.80 / 0.00`）
* `Ctrl+Alt+K`：开关全屏系统键透传（`Alt+Tab` / `Win`）
* `Ctrl+Alt+R`：让 Mac 虚拟屏自适应当前窗口大小
* `Ctrl+Alt+M`：最小化回到 Windows 桌面

### 方式二：微软自带「远程桌面连接 (`mstsc.exe`)」（端口 `3389`）
1. 按 `Win + R` 输入 `mstsc` 回车，输入 Mac 局域网 IP。
2. 输入你在 Mac 端 `~/code/local-rdp/rdp_config.json` 中配置的账号密码（首次启动会自动生成默认配置，建议修改默认密码）。
3. 首次弹出自签名证书提示点「是」即可进入桌面。

---

## 编译与开发

```powershell
# 同步代码到 Mac，自动 C++23 + Swift 编译、持久化证书签名并重启服务端
.\scripts\sync_and_build_mac.ps1 -Remote <user@mac-host> -RestartServer

# 编译并运行 Windows 端 C++23 RDP 协议单测
cmake --build rdp-core-cpp\build --config Release
.\rdp-core-cpp\build\Release\test_rdp_protocol.exe

# 编译 Windows 原生 C++23 客户端
cmake --build client-windows\build --config Release
```

---

## 验证环境说明

本项目已在以下实际环境中完成端到端构建与实测验证：
* **服务端**：Apple M4 Mac mini（无头虚拟显示器运行）
* **客户端**：Windows 11（AMD Ryzen 7 9800X3D + NVIDIA GeForce RTX 5080，4K@160Hz 主屏 + 2K 副屏）
* **网络**：2.5GbE 网线直连（实测 RTT ~0.3–0.4 ms，4K@160Hz HEVC 10-bit 单帧硬解 ~0.12 ms）
