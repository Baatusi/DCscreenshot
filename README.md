<div align="center">

# DCscreenshot

**极简 · 零外部依赖 · 原生高分屏适配的 Windows 轻量截图工具**

[简体中文](README.md) · [English](README.en.md) · [日本語](README.ja.md)

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-07C160?style=flat-square)
![Language](https://img.shields.io/badge/C%2B%2B-17%20(Win32%20%2F%20GDI%2B)-00599C?style=flat-square)
![License](https://img.shields.io/badge/License-MITNC--1.1-blue?style=flat-square)
![Dependencies](https://img.shields.io/badge/Runtime%20Deps-Zero-success?style=flat-square)

</div>

---

## 简介

`DCscreenshot` 是一款致敬微信截图手感的 Windows 原生极简截图工具。无需启动微信、无需安装 Python / .NET / VC++ 运行库，单个独立 `.exe` 仅约 **460 KB**，常驻系统托盘内存仅约 **1.5 MB**，开箱即用。

## 核心特性

- **单文件零依赖**：纯原生 C++（Win32 + GDI+ + DWM + 按需 COM/DXGI）静态链接 `/MT` 编译，拷贝到任意 Windows 10/11 电脑双击即运行。
- **极致轻量托盘挂载**：单实例防多开，后台静默驻留系统托盘（空闲内存约 1.5 MB，CPU 0%），支持应用内一键开关开机自启动（无需管理员权限）。
- **原生分辨率与高 DPI 适配**：启用 `Per-Monitor V2 DPI Awareness`，完整支持 `100% / 125% / 150% / 175% / 200%` 缩放与多显示器混用，输出真实物理分辨率，不模糊、不偏移。
- **类微信混合窗口与组件识别**：
  - 悬停窗口**上半头部（标题栏/标签栏/地址栏/工具栏）或四周边缘** → 自动框选**整个应用窗口**（通过 `DWMWA_EXTENDED_FRAME_BOUNDS` 剔除透明阴影边）；
  - 移入窗口**下半主内容区** → 自动识别**内部小组件/面板**（结合 Win32 子控件与按需异步 UI Automation 深度识别，支持资源管理器、浏览器、Electron、WinUI 等现代应用，截完即释放零常驻负载）；
  - 悬停时滚动**鼠标滚轮**或按 `Tab` 键可原地切换整窗与分区层级。
- **微调、放大镜与极简画笔**：
  - 单击窗口或拖拽框选后进入微调态，支持 8 方向缩放与拖动；
  - 实时显示原生像素尺寸气泡与局部像素放大镜（悬停时按 `C` 可快捷复制当前像素 `HEX` 色值）；
  - 内置极简画笔标注（6 种颜色、3 档粗细、`Ctrl+Z` 撤销）。
- **自动保存 + 一键粘贴**：默认保存为无损 `PNG`（可在设置切换高画质 `JPG`）至同级相对路径 `.\screenshot\`，同时以标准 `CF_DIB` 写入 Windows 剪贴板，在聊天软件、文档与浏览器中直接 `Ctrl+V` 粘贴。
- **自定义快捷键 & 可选 HDR 色彩校正**：默认 `Ctrl + Alt + +`（同时兼容主键盘 `=/+` 与小键盘 `+`），支持在设置中自由录制改键；内置可选 DXGI HDR 色调映射开关，防止 Windows HDR 模式下截图发白过曝。
- **原生安装与系统标准卸载**：附带纯 C++ 编写的原生单文件安装向导 `DCscreenshotSetup.exe`，支持自选安装目录、桌面/开始菜单快捷方式及 Windows「设置 → 应用」标准卸载（卸载时自动询问是否保留已有截图）。

## 快捷键与交互说明

| 操作 | 行为 |
| --- | --- |
| `Ctrl + Alt + +`（可在设置自定义） | 触发截图（默认同时支持主键盘 `=/+` 与小键盘 `+`） |
| 悬停 + 单击 | 一键选中高亮的整窗或组件并进入微调态 |
| 按住拖拽 | 自由框选任意大小区域 |
| 悬停时 `鼠标滚轮` / `Tab` | 在整窗与内部子组件层级之间切换 |
| 悬停时按 `C` | 复制鼠标中心像素的 `#RRGGBB` 色值到剪贴板 |
| 微调态按 `B` / 点画笔图标 | 开启或关闭画笔标注（可选 6 色 / 3 档粗细） |
| `Ctrl + Z` | 撤销上一笔标注 |
| `Enter` / 双击选区 / 点击 `✓` | 确认截图（保存至本地并自动复制到剪贴板） |
| `Esc` / 右键 | 返回重选或取消退出截图 |

## 快速开始

### 方式一：直接下载使用（推荐）
前往本仓库的 **Releases** 页面下载：
- `DCscreenshot.exe`：单文件绿色便携版，双击即用；
- `DCscreenshotSetup.exe`：单文件安装向导，可自选安装路径并支持系统卸载。

### 方式二：从源码编译

环境要求：Windows 10/11 + Visual Studio（包含「使用 C++ 的桌面开发」工作负载）。

```bat
_develop\build.bat
```

脚本采用全相对路径并自动检测本机 MSVC 环境，编译完成后会在项目根目录生成：
- `DCscreenshot.exe`（绿色便携单文件）
- `DCscreenshotSetup.exe`（原生单文件安装包）

## 项目结构

```text
DCscreenshot/
├── LICENSE                 # MITNC-1.1 协议全文
├── README.md               # 中文说明（本文件）
├── README.en.md            # English README
├── README.ja.md            # 日本語 README
├── .gitignore
└── _develop/
    ├── build.bat           # 一键全量编译脚本（全相对路径）
    ├── CMakeLists.txt      # CMake 构建配置（MSVC /MT 静态链接）
    ├── resources/          # 图标、高 DPI 清单与 Win32 资源脚本
    ├── tools/              # 多分辨率图标生成脚本
    └── src/
        ├── common/         # Per-Monitor V2 DPI 与相对路径工具
        ├── app/            # 托盘、配置、快捷键、截屏/HDR、窗口与 UIA 识别、遮罩与设置界面
        └── installer/      # 原生安装向导与系统标准卸载程序
```

## 许可协议

本项目采用 **[MIT + No Capture License (MITNC-1.1)](LICENSE)**（`SPDX-License-Identifier: LicenseRef-MITNC-1.1`）发布。详见 [LICENSE](LICENSE) 文件。
