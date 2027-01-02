<div align="center">

# DCscreenshot

**A quiet little screenshot and screen recorder that lives in your Windows tray**

Single file · Zero dependencies · Native high-DPI

[简体中文](README.md) · [English](README.en.md) · [日本語](README.ja.md)

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-07C160?style=flat-square)
![Language](https://img.shields.io/badge/C%2B%2B-17%20(Win32%20%2F%20GDI%2B%20%2F%20WGC)-00599C?style=flat-square)
![License](https://img.shields.io/badge/License-MITNC--1.1-blue?style=flat-square)
![Dependencies](https://img.shields.io/badge/Runtime%20Deps-Zero-success?style=flat-square)

</div>

---

## Overview

WeChat's screenshot tool has a feel that's hard to give up — but keeping a chat client open just to grab a screen region never felt right. DCscreenshot brings that same feel to a standalone tool.

It's a single `.exe` of about **385 KB**. No FFmpeg, Python, .NET, or VC++ Redistributable: copy it to any Windows 10/11 machine and double-click. It sits in the system tray at around **1.5 MB** of memory and 0% CPU, and only really wakes up when you press the hotkey.

## Features

### Screenshots

- **Understands window structure**: Hover over the top of a window (title bar, tabs, address bar, toolbar) or its edges and the whole window is selected, with the invisible drop shadow trimmed via `DWMWA_EXTENDED_FRAME_BOUNDS`. Move into the content area below and it picks out individual panels and controls instead, combining Win32 child windows with an on-demand, asynchronous UI Automation scan. That covers File Explorer, browsers, Electron, and WinUI apps, and the scanner is torn down as soon as the capture is done. Scroll the mouse wheel or press `Tab` while hovering to move between window and component levels.
- **Refine and pick colors**: Once a region is selected, resize or move it with eight handles. A live badge shows the size in physical pixels, and a pixel magnifier follows the cursor — press `C` while hovering to copy the center pixel as `#RRGGBB`.
- **A brush, and nothing more**: 6 colors, 3 stroke widths, `Ctrl + Z` to undo.

### Recording

- **Silent MP4, GPU end to end**: `Windows.Graphics.Capture` grabs the frames, `D3D11 VideoProcessor` converts `BGRA → NV12` (BT.709) on the GPU, and Media Foundation encodes H.264 in hardware, falling back to software when no hardware encoder is available. Choose 30 or 60 FPS and whether to show the cursor; when the screen is static, the previous frame is reused instead of being converted again.
- **A window, or any region**: Window recording follows the window as it moves and saves automatically when it closes. Or just drag out a region.
- **Controls that stay out of the shot**: While recording, all you see is a thin four-sided border and a small, draggable dark timer pill (pause / resume / stop). Both — along with any screenshot overlay you open mid-recording — are kept out of the video with `WDA_EXCLUDEFROMCAPTURE`.

### Everywhere

- **Saved, and already on your clipboard**: Screenshots are saved as lossless 24-bit PNG (or high-quality JPG, in Settings) to a `.\screenshot\` folder next to the app, and copied to the clipboard as `CF_DIB`. Recordings are saved as `Record_YYYYMMDD_HHMMSS.mp4` and copied as a file via `CF_HDROP`, so a single `Ctrl + V` sends them in WeChat, QQ, Feishu, or File Explorer.
- **True native pixels**: Per-Monitor V2 DPI awareness keeps captures sharp and correctly aligned at every scale from 100% to 200%, including mixed-DPI multi-monitor setups.
- **No washed-out HDR**: Optional DXGI HDR tone mapping keeps captures from looking blown out when Windows HDR is on.
- **Two hotkeys, both yours**: Screenshot defaults to `Ctrl + Alt + +` (main-row `=/+` or numpad `+`), recording to `Ctrl + Alt + R`. Rebind or swap either in Settings.
- **Light, and tidy after itself**: Pure C++17 (Win32 + GDI+ + DWM, with DXGI, WGC, and Media Foundation loaded only when needed), statically linked with `/MT`. It runs as a single instance, and after a recording it releases GPU and encoder resources and drops back to about 1.6 MB. Launch-at-startup is a toggle in Settings — no administrator rights required.
- **A proper installer, too**: An optional single-file setup wizard written in C++ and compressed with LZMS (about **372 KB**). It lets you choose the install folder, creates Desktop and Start Menu shortcuts, and registers a standard uninstaller under Settings → Apps, which asks whether to keep your saved files.

## Controls & Shortcuts

| Input | What it does |
| --- | --- |
| `Ctrl + Alt + +` (customizable) | Start a screenshot (main-row `=/+` and numpad `+` both work by default) |
| `Ctrl + Alt + R` (customizable) | Start selecting a recording area; press again while recording to stop and save |
| Hover, then click | Screenshot: select the window or component. Recording: select the whole window (moving or resizing the frame switches to region recording) |
| Click and drag | Draw any region (recording regions are kept within a single monitor) |
| Mouse wheel / `Tab` while hovering (screenshot) | Move between window and component levels |
| `C` while hovering (screenshot) | Copy the center pixel as `#RRGGBB` |
| `B` / brush icon after selecting (screenshot) | Toggle brush annotation |
| `Enter` / double-click / confirm button | Finish the screenshot (save + copy), or start recording |
| `Esc` / right-click | Go back and reselect, or exit |

## Getting Started

### Download (recommended)

Grab a build from the **Releases** page:

- `DCscreenshot.exe` — portable, just double-click;
- `DCscreenshotSetup.exe` — installer with a custom install path and a system uninstaller.

### Build from source

You'll need Windows 10 (1903+) / 11 and Visual Studio with the "Desktop development with C++" workload.

```bat
_develop\build.bat
```

The script uses relative paths only and finds MSVC through `vswhere.exe`. When it's done, the repository root contains:

- `DCscreenshot.exe` (portable)
- `DCscreenshotSetup.exe` (installer)

## Project Structure

```text
DCscreenshot/
├── LICENSE                 # MITNC-1.1 license text
├── README.md               # Simplified Chinese README
├── README.en.md            # English README (this file)
├── README.ja.md            # Japanese README
├── .gitignore
└── _develop/
    ├── build.bat           # One-step build script (relative paths only)
    ├── CMakeLists.txt      # CMake configuration (MSVC, /MT static link)
    ├── resources/          # Icon, PerMonitorV2 manifest, Win32 .rc files
    ├── tools/              # Multi-resolution .ico generator and LZMS packer
    └── src/
        ├── common/         # Per-Monitor V2 DPI and relative-path helpers
        ├── app/            # Tray, config, hotkeys, capture & HDR, window & UIA detection, overlay, settings UI
        │   └── recorder/   # WGC source, Media Foundation H.264 encoder, capture-excluded HUD, session
        └── installer/      # Setup wizard and system uninstaller
```

## License

Released under the **[MIT + No Capture License (MITNC-1.1)](LICENSE)** (`SPDX-License-Identifier: LicenseRef-MITNC-1.1`). See [LICENSE](LICENSE) for the full terms.
