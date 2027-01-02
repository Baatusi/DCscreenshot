<div align="center">

# DCscreenshot

**一个安静待在托盘里的 Windows 截图与录屏工具**

单文件 · 零依赖 · 原生高分屏

[简体中文](README.md) · [English](README.en.md) · [日本語](README.ja.md)

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-07C160?style=flat-square)
![Language](https://img.shields.io/badge/C%2B%2B-17%20(Win32%20%2F%20GDI%2B%20%2F%20WGC)-00599C?style=flat-square)
![License](https://img.shields.io/badge/License-MITNC--1.1-blue?style=flat-square)
![Dependencies](https://img.shields.io/badge/Runtime%20Deps-Zero-success?style=flat-square)

</div>

---

## 简介

习惯了微信截图的手感，却不想为了截一张图专门开着微信——DCscreenshot 就是为此而写的。

它只是一个约 **385 KB** 的 `.exe`，不需要 FFmpeg、Python、.NET 或 VC++ 运行库，拷到任意一台 Windows 10/11 电脑上双击就能用。平时安静地待在系统托盘里，空闲内存约 **1.5 MB**，CPU 占用为零；只有按下快捷键时，它才真正醒来。

## 特性

### 截图

- **看得懂窗口结构**：鼠标停在窗口上半部分（标题栏、标签栏、地址栏、工具栏）或边缘时，选中整个窗口，并借助 `DWMWA_EXTENDED_FRAME_BOUNDS` 裁掉透明阴影；移到下半部分的内容区，则识别内部的面板与控件。后者结合了 Win32 子窗口与按需启动的异步 UI Automation 扫描，资源管理器、浏览器、Electron、WinUI 应用都能认出来，截完即释放，不留常驻开销。悬停时滚动滚轮或按 `Tab`，可以在整窗与子组件之间切换层级。
- **精修与取色**：选中后可用 8 个方向的手柄缩放、拖动；选区旁实时显示物理像素尺寸，并附带像素放大镜——悬停时按 `C`，即可复制中心像素的 `#RRGGBB` 色值。
- **够用就好的画笔**：6 种颜色、3 档粗细，`Ctrl + Z` 撤销。

### 录屏

- **GPU 全链路的无声 MP4**：`Windows.Graphics.Capture` 负责采集，`D3D11 VideoProcessor` 在 GPU 上完成 BT.709 的 `BGRA → NV12` 转换，再交给 Media Foundation 做 H.264 硬件编码（没有硬件编码器时自动回退到软件编码）。支持 30 / 60 FPS 与光标显示开关；画面静止时直接复用上一帧，不做多余的转换。
- **整窗或任意区域**：整窗录制会跟随窗口移动，窗口关闭时自动保存；也可以自由框选任意区域。
- **不会入镜的控件**：录制时屏幕上只有四条细边框和一枚可拖动的深色计时条（暂停 / 继续 / 停止）。它们，连同录制途中唤出的截图遮罩，都通过 `WDA_EXCLUDEFROMCAPTURE` 排除在成片之外。

### 通用

- **存好，也放进剪贴板**：截图默认保存为 24 位无损 PNG（可在设置中改为高画质 JPG），放在程序同级的 `.\screenshot\` 目录，同时以 `CF_DIB` 写入剪贴板。录屏保存为 `Record_YYYYMMDD_HHMMSS.mp4`，并以 `CF_HDROP` 文件形式写入剪贴板——在微信、QQ、飞书或资源管理器里直接 `Ctrl + V`，就能发出去。
- **原生分辨率，不糊不偏**：启用 Per-Monitor V2 DPI 感知，在 100% 到 200% 的各档缩放、以及混合 DPI 的多显示器环境下，输出的都是真实的物理像素。
- **HDR 下不发白**：可选的 DXGI HDR 色调映射，避免在 Windows HDR 模式下截出一片过曝。
- **两个快捷键，都能改**：截图默认 `Ctrl + Alt + +`（主键盘 `=/+` 与小键盘 `+` 均可），录屏默认 `Ctrl + Alt + R`，都可以在设置中重新录制或互换。
- **轻，而且用完即走**：纯 C++17 编写（Win32 + GDI+ + DWM；DXGI、WGC 与 Media Foundation 按需动态加载），`/MT` 静态链接。单实例运行，录屏结束后释放 GPU 与编码器资源，内存回落到 1.6 MB 左右。开机自启可在设置里直接开关，无需管理员权限。
- **正经的安装与卸载**：另附一个纯 C++ 编写、LZMS 压缩的单文件安装向导（约 **372 KB**），可自选安装目录、创建桌面与开始菜单快捷方式，也能从「设置 → 应用」中标准卸载；卸载时会询问是否保留已保存的文件。

## 快捷键与操作

| 操作 | 效果 |
| --- | --- |
| `Ctrl + Alt + +`（可自定义） | 开始截图（默认同时响应主键盘 `=/+` 与小键盘 `+`） |
| `Ctrl + Alt + R`（可自定义） | 开始框选录屏区域；录制中再按一次，立即停止并保存 |
| 悬停后单击 | 截图时选中整窗或组件；录屏时选中整窗（拖动或调整边框后转为区域录制） |
| 按住拖拽 | 自由框选任意区域（录屏区域会限制在单个显示器内） |
| 悬停时滚动滚轮 / 按 `Tab`（截图） | 在整窗与内部子组件之间切换层级 |
| 悬停时按 `C`（截图） | 复制鼠标中心像素的 `#RRGGBB` 色值 |
| 选中后按 `B` / 点击画笔图标（截图） | 开关画笔标注 |
| `Enter` / 双击选区 / 点击确认 | 完成截图（保存并写入剪贴板），或开始录屏 |
| `Esc` / 右键 | 返回重选，或退出 |

## 快速开始

### 直接下载（推荐）

在 **Releases** 页面下载：

- `DCscreenshot.exe`：绿色便携版，双击即用；
- `DCscreenshotSetup.exe`：安装向导，可自选路径，支持系统卸载。

### 从源码编译

需要 Windows 10（1903+）/ 11，以及安装了「使用 C++ 的桌面开发」工作负载的 Visual Studio。

```bat
_develop\build.bat
```

脚本全程使用相对路径，会自动找到本机的 MSVC 环境，完成后在仓库根目录生成：

- `DCscreenshot.exe`（便携单文件）
- `DCscreenshotSetup.exe`（单文件安装包）

## 项目结构

```text
DCscreenshot/
├── LICENSE                 # MITNC-1.1 协议全文
├── README.md               # 中文说明（本文件）
├── README.en.md            # English README
├── README.ja.md            # 日本語 README
├── .gitignore
└── _develop/
    ├── build.bat           # 一键编译脚本（全相对路径）
    ├── CMakeLists.txt      # CMake 构建配置（MSVC /MT 静态链接）
    ├── resources/          # 图标、高 DPI 清单与 Win32 资源脚本
    ├── tools/              # 多分辨率图标生成脚本与 LZMS 打包工具
    └── src/
        ├── common/         # Per-Monitor V2 DPI 与相对路径工具
        ├── app/            # 托盘、配置、快捷键、截屏与 HDR、窗口与 UIA 识别、遮罩与设置界面
        │   └── recorder/   # WGC 采集、Media Foundation H.264 编码、防入镜悬浮栏与录制会话
        └── installer/      # 安装向导与系统卸载程序
```

## 许可协议

本项目以 **[MIT + No Capture License (MITNC-1.1)](LICENSE)**（`SPDX-License-Identifier: LicenseRef-MITNC-1.1`）发布，完整条款见 [LICENSE](LICENSE)。
