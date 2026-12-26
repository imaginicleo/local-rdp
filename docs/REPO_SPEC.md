# LocalRDP 仓库分层与构建规范（REPO_SPEC）

本文档说明 LocalRDP 的 **ABC（App → Base → Common）** 源码级分层架构（统一收口在 `src/` 下）、双向同构设计（Windows ↔ macOS）以及各端按需构建产物规范。

## 1. 顶层目录与分层映射

```text
local-rdp/
├── src/
│   ├── common/          # [C 层] proto / rdp / pal / utils
│   ├── base/            # [B 层] session / engines/windows / capi
│   └── apps/            # [A 层] windows-winui3 / windows-host / macos-host / macos-viewer
├── tests/               # 单元测试（不依赖 UI）
├── scripts/             # 构建与同步脚本
├── docs/                # 架构与规范文档
├── AGENT.md             # 仓库级 Agent 协作约束
├── CMakeLists.txt       # 根构建入口
├── LICENSE
└── README.md
```

## 2. 按端构建命令

### Windows 端（CMake C++23 + .NET WinUI 3）
```powershell
# 1. 构建 C 层 + B 层 C ABI DLL + Windows Host CLI + 单测
cmake -S . -B build-abc -DLRDP_BUILD_TESTS=ON -DLRDP_BUILD_WIN_BASE=ON
cmake --build build-abc --config Release
ctest --test-dir build-abc -C Release --output-on-failure

# 2. 构建 A 层 WinUI 3 应用（自动拷贝 local_rdp_base.dll）
dotnet build src/apps/windows-winui3/LocalRDP.WinUI.csproj -c Release -p:Platform=x64
```

### macOS 端（SwiftPM）
```powershell
# 从 Windows 同步 src/ 到 Mac mini，编译签名 LocalRDPServer.app 并重启
.\scripts\sync_and_build_mac.ps1 -RestartServer
```
