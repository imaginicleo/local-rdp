# LocalRDP — macOS 原生 RDP / 低延迟串流服务端 + Windows 原生客户端

专为 **Windows (9800X3D + RTX 5080) ↔ Mac mini (Apple M4，支持拔掉 HDMI 无头运行)** 打造的原生 **C++23 / Objective-C / Swift** 远程桌面工具。

架构与分层设计详见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

---

## 核心特性

* **微软远程桌面 (`mstsc.exe`) 零配置直连（端口 `3389`）**
  * 纯 **C++23** 独立实现的 RDP 服务端核心（`rdp-core-cpp/`，零外部依赖），支持 **NLA / CredSSP v5–v6 + NTLMv2 (`PROTOCOL_HYBRID_EX` / `PROTOCOL_HYBRID`)** 及 TLS 1.2 回退。
  * **H.265 / HEVC 4:2:0** 优先协商（更高压缩比，自动回退 **H.264 AVC420**），全部走 Apple M4 `VideoToolbox` 低延迟硬编（0 B 帧）。
  * **动态分辨率与无头虚拟显示器**：拔掉 Mac mini HDMI 显示器也能通过 `CGVirtualDisplay` 自动创建虚拟屏，支持 **2K/4K 伪 Retina HiDPI 超采样**（如 2K 屏默认 `2048×1152` 2x Retina 渲染、GPU 硬件下缩至点对点 `2560×1440` 输出），并响应 `mstsc.exe` 的 `MS-RDPEDISP` 实时改分辨率。
  * **中文语境优化**：原生支持 Windows 中文输入法 Unicode 注入（`FASTPATH_INPUT_EVENT_UNICODE` → `CGEventKeyboardSetUnicodeString`）、`CLIPRDR` 双向中文 UTF-16LE 剪贴板、智能 `Ctrl+C/V/X/A/Z/S/F/W` → `Cmd` 映射（保留 `Ctrl+Space` 切输入法）。
  * **系统音频回传**：通过 `ScreenCaptureKit`（macOS 13+）+ `RDPSND` 传输 48kHz 立体声 PCM 系统音频。
* **自研极简低延迟原生通道（端口 `3399`）**
  * 配套 Windows 原生 C++23 客户端（`client-windows/`，D3D11 + Media Foundation RTX 5080 NVDEC 零拷贝硬解，`0.14ms` 级解码）。
* **可配置画质与压缩比（`~/code/local-rdp/rdp_config.json`）**
  * 首次启动自动生成配置文件，支持 `profile`（`smooth` / `sharp` / `compact`）、`codec`（`auto` / `hevc` / `h264`）、`defaultBitrateMbps`、`defaultFps`、`quant`、`rdpUsername`/`rdpPassword`、`enableAudio`、`autoShortcutMapping` 等全部参数自定义。

---

## 快速上手

### 方式一：直接用 Windows 自带「远程桌面连接 (`mstsc.exe`)」连 Mac mini（推荐）
1. 按 `Win + R` 输入 `mstsc` 回车。
2. 计算机输入你的 Mac 局域网 IP（例如 `192.168.x.x` 或直连网线 IP）。
3. 凭据输入你在 Mac 端 `~/code/local-rdp/rdp_config.json` 中配置的账号密码（首次启动会自动生成默认配置，建议修改默认密码）。
4. 首次弹出自签名证书提示点「是」即可进入 2K/4K 伪 Retina 或自适应分辨率的 Mac 桌面。

### 方式二：使用自研 Windows C++23 客户端（端口 `3399`）
```powershell
.\scripts\start_client.ps1 -HostAddr <your-mac-ip>
# 快捷键：F11 / Ctrl+Alt+F 全屏，Ctrl+Alt+R 让 Mac 虚拟屏自适应当前窗口大小
```

### 日常开发与同步编译
```powershell
# 同步代码到 Mac mini，自动 C++23 + Swift 编译、持久化证书签名并重启服务端
.\scripts\sync_and_build_mac.ps1 -RestartServer

# 编译并运行 Windows 端 C++23 RDP 协议单测
cmake --build rdp-core-cpp\build --config Release
.\rdp-core-cpp\build\Release\test_rdp_protocol.exe

# 编译 Windows C++23 客户端
cmake --build client-windows\build --config Release
```
