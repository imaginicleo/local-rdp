# AGENT.md — LocalRDP 仓库级工程规范与 Agent 协作约束

本文件定义了 **LocalRDP** 仓库的强制工程规范、架构边界、安全红线与开发约定。所有后续参与本仓库开发的 AI Agent 与开发者必须严格遵守。

---

## 1. 绝对红线（Hard Constraints）

### 1.1 严禁删除操作（ZERO-DELETE RULE）
- **禁止在 Windows 或 macOS 上执行任何文件/目录删除命令**，包括但不限于：`rm`、`rm -rf`、`del`、`erase`、`Remove-Item`、`rmdir`、`unlink`、`git rm`、`git clean`、`rsync --delete`。
- 如需更新文件，只能**原地覆写**或**创建新文件/新目录**；如需忽略本地私有文件，通过 `.gitignore` 排除。

### 1.2 公开仓库隐私脱敏门禁（Pre-Push Privacy Gate）
- 除非用户明确要求，否则**不要主动执行 `git push`**。
- 每次向任何公开远端（如 GitHub）推送前，**必须**执行全量隐私与敏感文件扫描，确保 **0 命中**：
  - 严禁包含：个人用户名、真实局域网/直连 IP（如 `192.168.1.x`、`10.10.10.x`）、本机绝对用户目录路径（`C:\Users\...`、`/Users/...`）、明文真实密码。
  - 严禁提交：`*.rdp`、`rdp_config.json`、`*.p12`、`*.key`、`*.crt`、`*.keychain-db`、编译产物与日志。
  - 默认占位符统一使用：`127.0.0.1`、`macuser`、`changeme`。

### 1.3 Git 提交规范
- 遵循 **Conventional Commits**（`feat(...)` / `fix(...)` / `perf(...)` / `refactor(...)` / `docs(...)` / `chore(...)`）。
- **每完成一个可独立编译/验证的里程碑即做一次原子提交**，禁止把跨多个无关模块的改动堆成一个巨型 commit。

---

## 2. ABC 源码级单向分层架构（Strict One-Way Dependency）

本仓库采用 **ABC（App → Base → Common）源码级静态分层 + 双向同构（Host / Viewer）+ 跨语言极简 C ABI** 架构：

```text
apps/   (A 层)  ──▶  薄产品壳与 UI（WinUI 3 .NET / macOS SwiftUI / CLI 调试壳）
  │                  只负责：界面、配置、托盘、权限引导、装配 Host/Viewer 角色
  ▼                  跨语言唯一通道：base/capi 纯 C ABI
base/   (B 层)  ──▶  领域引擎与各端平台实现（原生 C++23 / ObjC / Swift）
  │                  • base/session   (HostSession / ViewerSession / 重连 / 流控)
  │                  • base/input     (键位映射 / 中文 IME / 剪贴板逻辑)
  │                  • base/engines/  (windows: DXGI DD / NVENC / NVDEC / D3D11 / WASAPI)
  │                                   (macos: ScreenCaptureKit / VideoToolbox / Metal / CGVirtualDisplay)
  │                  • base/capi      (导出 local_rdp_base.dll / 静态库，纯 C 头文件)
  ▼
common/ (C 层)  ──▶  100% 平台无关公共基建（零 UI、零重系统 SDK）
                     • common/proto   (私有协议 v2 线缆定义与编解码)
                     • common/rdp     (标准 RDP 协议引擎：NLA/CredSSP/MCS/RDPGFX/CLIPRDR/RDPSND)
                     • common/pal     (极薄平台抽象：Socket / MonotonicClock / Log)
                     • common/utils   (轻量控制面 EventBus / RingBuffer / Stats)
```

### 强制依赖约束（编译期守门）
1. **`common/` 不得反向依赖 `base/` 或 `apps/`**；除 `common/pal/` 外，严禁出现 `#ifdef _WIN32` / `#ifdef __APPLE__` 或 OS SDK 头文件。
2. **`base/` 不得反向依赖 `apps/`**；`base/engines/windows` 与 `base/engines/macos` 严禁互相引用。
3. **`apps/`（托管 UI 壳）只能通过 `base/capi/` 的纯 C ABI 与底层交互**，严禁绕过 `capi` 耦合 `base` 内部 C++ 类型。
4. **热路径 vs 控制面分离**：
   - **热路径**（视频帧、PCM 音频、高频鼠标移动）必须在原生 `base/` 内部直连闭环，**严禁跨 P/Invoke 或进入通用事件总线**。
   - **控制面**（连接/断联/重连、分辨率与 HiDPI 变更、光标模式、每秒遥测统计）通过 `common/utils/event_bus.h` 或 C ABI 回调通知上层 `apps/`。

---

## 3. 跨语言 C ABI 规范（`base/capi`）

- **不透明句柄**：所有跨边界对象使用不透明指针（如 `typedef struct LrdpViewer* LrdpViewerHandle;`），成对提供 `create` / `destroy`。
- **前向兼容结构体**：配置结构体首字段固定 `uint32_t structSize; uint32_t abiVersion;`，新增字段仅追加在末尾。
- **异常隔离**：所有 `extern "C"` 导出函数内部必须 `try { ... } catch (...)` 捕获所有 C++ 异常，绝不允许异常跨越 C ABI 边界。
- **渲染对接**：
  - WinUI 3：C++ 侧支持 `attach_swapchain_panel(IUnknown* panel)`（`ISwapChainPanelNative::SetSwapChain`）与 `attach_hwnd(HWND)`（`ALLOW_TEARING` 全屏零 VSync）双模式。
  - macOS：支持 `CAMetalLayer` / `MTKView` 零拷贝渲染。

---

## 4. 编解码、低延迟与交互工程准则

1. **只走现代硬件编解码**：支持 **AV1 10-bit**、**HEVC 10-bit (Main10 / P010)**、**HEVC 8-bit (NV12)**、**H.264 (High / NV12)**；不实现传统位图编解码器（RemoteFX/Progressive/Planar/ClearCodec）。
2. **低延迟红线**：
   - macOS `VideoToolbox` 必须开启 `EnableLowLatencyRateControl` + `RequireHardwareAcceleratedVideoEncoder` + `AllowFrameReordering = false`，并将内部在途编码队列限制在 **`<= 2` 帧**（避免 5–6 帧排队导致 100ms+ 延迟）。
   - Windows `Media Foundation` / `NVENC` 必须开启低延迟模式（`MF_LOW_LATENCY` / `CODECAPI_AVLowLatencyMode`）与 D3D11 DXVA 零拷贝。
   - 严禁在 VideoToolbox 输出回调中重入 `VTCompressionSessionEncodeFrame`，严禁持锁执行 `VTCompressionSessionInvalidate` 或阻塞式网络写。
   - Windows 主消息循环使用 `MsgWaitForMultipleObjects` 而非 `Sleep()`，消除输入唤醒抖动。
3. **中文语境与跨平台输入体验**：
   - 中文 IME 走 Unicode 直注（`LRDP_MSG_UNICODE_EVENT` / RDP `FASTPATH_INPUT_EVENT_UNICODE`）。
   - 物理键位自适应：Windows `[Ctrl][Win][Alt]` → macOS `[Control][Option][Command]`（可配置 `swapWinAlt`）；失去焦点（`WM_KILLFOCUS`）时必须释放远端全部修饰键，防止粘滞 `Option/Alt` 导致 Terminal 乱码。
   - 全屏必须提供**顶部悬停 TopBar** 及永不被钩子吞噬的本地逃生热键（`F11`、`Ctrl+Alt+F/K/M/R/H/S/C`）。
   - 支持 **0ms 本地光标 / 远端原生光标** 零黑屏动态热切、**断联自动重连**、与 Windows 对齐的滚轮速度（默认 `96 px/格`，可配置）。

---

## 5. 编译与验收基线

- **C++ 标准**：全仓库 C++ 目标统一使用 **C++23**（MSVC 需加 `/utf-8` 兼容中文系统代码页）。
- **单测必跑**：改动 `common/` 后必须构建并运行 `test_rdp_protocol` 与 `test_common_utils`，全部通过方可提交。
- **macOS 签名**：Mac 端 `.app` 必须使用持久化自签名证书签名，确保 TCC（录屏/辅助功能）权限在重编后不失效。
