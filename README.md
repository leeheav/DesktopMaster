# DesktopMaster（桌面大师 V1.0）

一款面向 Windows 11 x64 的私人定制、原生轻量桌面整理与美化工具。采用 **C++20 原生常驻核心 + WinUI 3 按需设置中心** 混合架构，兼顾极致的低 CPU / 低内存占用与现代 **iOS 液态玻璃** 视觉观感。

## 核心特性

- **极致性能与零静置开销**
  - 常驻桌面核心（`DeskMasterCore.exe` + `DeskMasterGuard.exe`）静置 **0.00% CPU**，常驻私有内存 **~20 MB**（无 GPU 驱动常驻负载、无轮询定时器）。
  - 设置中心（`DeskMasterUI.exe`）按需拉起，关闭窗口即彻底退出，零内存残留。
  - 锁屏与全屏游戏自动暂停后台缓存任务，释放瞬态资源。

- **桌面卡片收纳与文件夹窗口**
  - 支持将桌面应用、文档、文件夹自动归类到半透明桌面卡片，支持拖拽吸附、滚轮滚动、卷起折叠、锁定与网格/列表视图切换。
  - 支持**直接双击卡片标题栏**或右键「重命名卡片」自定义卡片名字，也可在主界面集中改名与管理。
  - 支持将任意本地文件夹映射为桌面「文件夹窗口」，不搬动原目录即可随时浏览与操作。
  - 兼容 Windows 11 22H2 / 23H2 / 24H2 / 26H2，异常退出由独立轻量守护进程在百毫秒级自动恢复系统原生桌面图标。

- **6 套精美预设卡片风格**
  - **iOS 液态玻璃（默认）** / **极简浅白** / **欧式典雅** / **糖果卡通** / **赛博霓虹** / **森系柔和**。
  - 全部基于离线静态高斯模糊与纯 CPU Direct2D 合成，零常驻 GPU 渲染开销。

- **安全一键整理与跨重启撤销**
  - **方式一：智能卡片归类（默认推荐）**——零真实文件移动，随时一键撤回。
  - **方式二：真实归档进文件夹**——强预览二次确认、每批 ≤10 项、同卷受管目录限制、同名绝不静默覆盖，完整日志持久化至 SQLite 支持跨重启核验与逆向还原。

- **离线静态分块壁纸**
  - 内置单图、左右/上下双分、三区非对称、四宫格、六宫格布局模板。
  - 基于 Windows WIC 流式解码离线合成，支持间距、圆角、暗化蒙版、自动避让任务栏与一键恢复原壁纸。

## 目录结构

```text
DesktopMaster/
├── apps/
│   ├── DeskMasterCore/     # C++20 Win32 + Direct2D/DirectWrite 常驻桌面核心
│   ├── DeskMasterGuard/    # 极简桌面图标崩溃恢复守护进程 (< 1 MB)
│   └── DeskMasterUI/       # .NET 8 + WinUI 3 液态玻璃设置与壁纸编辑器
├── libs/
│   └── DeskMasterEngine/   # C++20 共享引擎（配置、IPC、SQLite、规则、整理、WIC 壁纸）
├── tests/                  # GoogleTest 单元测试套件
├── cmake/                  # CMake 依赖管理配置
└── scripts/                # 环境初始化、构建、性能采样与发布打包脚本
```

## 快速构建

环境要求：Windows 11 x64、Visual Studio 2022/2026（含 C++ 桌面开发与 Win11 SDK）、CMake、Ninja、.NET 8 SDK。

```powershell
# 编译 Release 版本并运行全部单元测试
pwsh -NoProfile -ExecutionPolicy Bypass -File .\scripts\build-all.ps1 -Config Release

# 生成便携版 ZIP 与免 UAC 用户安装目录（输出至 dist/）
pwsh -NoProfile -ExecutionPolicy Bypass -File .\scripts\package-release.ps1
```

## 文档

- [产品需求文档](桌面大师%20V1.0%20产品需求文档.md)
- [系统架构与详细技术设计文档](桌面大师%20V1.0%20系统架构与详细技术设计文档.md)
- [开发里程碑与任务拆解计划](桌面大师%20V1.0%20开发里程碑与任务拆解计划.md)
