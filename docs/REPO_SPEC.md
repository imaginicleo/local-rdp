# LocalRDP 仓库分层与构建规范（REPO_SPEC）

本文档说明 LocalRDP 的 **ABC（App → Base → Common）** 源码级分层架构、双向同构设计（Windows ↔ macOS）以及各端按需构建产物规范。

## 1. 模块分层映射

| 层级 | 目录 | 语言 | 职责 | 产物形态 |
|---|---|---|---|---|
| **C 层** | `common/proto` | C / C++23 | 私有高刷协议 v2 线缆定义（H.264 / HEVC8 / HEVC10 / AV1-10 / Audio / IME / Cursor） | Header-only |
| **C 层** | `common/rdp` | C++23 | 零依赖标准 RDP 协议引擎（NLA/CredSSP/NTLMv2/MCS/RDPGFX/CLIPRDR/RDPSND） | 静态库 `lrdp_rdp_core` |
| **C 层** | `common/pal` | C++23 | 极薄跨平台抽象（Socket / MonotonicClock / Log） | 静态库 `lrdp_common_pal` |
| **C 层** | `common/utils` | C++23 | 控制面轻量 `EventBus`、统计器与通用工具 | Header-only |
| **B 层** | `base/session` | C++23 | 双向同构会话状态机（`ViewerSession` / `HostSession`、心跳、重连、流控） | 静态库 `lrdp_base_session` |
| **B 层** | `base/engines/windows` | C++23 | Windows Viewer（MF DXVA/NVDEC + D3D11/SwapChainPanel/CAS + WASAPI）与 Windows Host（DXGI DD + MF NVENC + WASAPI Loopback + SendInput） | 静态库 `lrdp_engine_win` |
| **B 层** | `base/engines/macos` | Swift / ObjC | macOS Host（ScreenCaptureKit + VideoToolbox + CGVirtualDisplay + CGEvent）与 macOS Viewer（VideoToolbox 解码 + Metal 渲染 + CoreAudio） | SwiftPM 模块 |
| **B 出口** | `base/capi` | C / C++23 | 纯 C ABI 稳定接口（`lrdp_viewer_c.h` / `lrdp_host_c.h`） | 动态库 `local_rdp_base.dll` |
| **A 层** | `apps/windows-winui3` | C# (.NET 8/10 + WinUI 3) | 现代 Fluent UI 双向客户端（`<SwapChainPanel>` 零拷贝挂载 + 悬浮 TopBar + Host 开关） | `LocalRDP.WinUI.exe` + `local_rdp_base.dll` |
| **A 层** | `apps/windows-host` | C++23 | 轻量无头 Windows 推流端 CLI（直接调用 `local_rdp_base.dll`） | `local_rdp_win_host.exe` |
| **A 层** | `apps/macos-viewer` | Swift / Metal | macOS 原生拉流客户端（连接 Windows Host，支持 4K@160Hz HEVC/AV1 硬解 + Metal CAS + CoreAudio） | `LocalRDPViewer.app` |

## 2. 按端构建命令

### Windows 端（CMake C++23 + .NET WinUI 3）
```powershell
# 1. 构建 C 层 + B 层 C ABI DLL + Windows Host CLI + 单测
cmake -S . -B build-abc -DLRDP_BUILD_TESTS=ON -DLRDP_BUILD_WIN_BASE=ON
cmake --build build-abc --config Release
ctest --test-dir build-abc -C Release --output-on-failure

# 2. 构建 A 层 WinUI 3 应用（自动拷贝 local_rdp_base.dll）
dotnet build apps/windows-winui3/LocalRDP.WinUI.csproj -c Release -p:Platform=x64
```

### macOS 端（SwiftPM）
```bash
# 构建 macOS 原生 Viewer（连接 Windows Host）
cd apps/macos-viewer && swift build -c release
```
