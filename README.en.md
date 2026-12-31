<div align="center">

# DCscreenshot

**Minimalist, Zero-Dependency, Native High-DPI Screenshot & Silent Screen Recording Tool for Windows**

[简体中文](README.md) · [English](README.en.md) · [日本語](README.ja.md)

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-07C160?style=flat-square)
![Language](https://img.shields.io/badge/C%2B%2B-17%20(Win32%20%2F%20GDI%2B%20%2F%20WGC)-00599C?style=flat-square)
![License](https://img.shields.io/badge/License-MITNC--1.1-blue?style=flat-square)
![Dependencies](https://img.shields.io/badge/Runtime%20Deps-Zero-success?style=flat-square)

</div>

---

## Overview

`DCscreenshot` is an ultra-lightweight native Windows screenshot and silent MP4 screen recording utility inspired by WeChat Screenshot's effortless ergonomics—without needing WeChat or FFmpeg. Compiled as a single standalone `.exe` (~**385 KB**) with zero runtime dependencies and ~**1.5 MB** idle tray memory footprint.

## Key Features

- **Zero External Dependencies**: Written in native C++17 (Win32 + GDI+ + DWM + on-demand dynamic loading of DXGI / WGC / Media Foundation) with static CRT linking (`/MT`). Drop the single `.exe` onto any Windows 10/11 PC and run immediately—no FFmpeg, Python, .NET, or VC++ Redistributable required. After recording finishes, GPU and encoder resources are released and idle RAM returns to ~1.6 MB.
- **Ultra-Lightweight System Tray App**: Single-instance design that stays silently in the system tray (~1.5 MB idle RAM, 0% CPU). Toggle launch-at-startup directly in Settings without administrator privileges.
- **Native Physical Resolution & High-DPI Support**: Built with `Per-Monitor V2 DPI Awareness` for crisp scaling across `100% / 125% / 150% / 175% / 200%` and mixed-DPI multi-monitor setups, capturing true native pixels.
- **Hybrid Smart Window & Component Detection (Screenshot)**:
  - Hover the **upper header area (title bar / tabs / address bar / toolbar) or outer frame** → highlights the **entire application window** (using `DWMWA_EXTENDED_FRAME_BOUNDS` to strip invisible drop-shadow borders).
  - Move into the **lower content body** → automatically detects **inner sub-components/panels** via Win32 child HWNDs plus an on-demand asynchronous Windows UI Automation scanner (supporting File Explorer, Chrome/Edge, Electron, and WinUI apps; torn down immediately after capture for zero idle overhead).
  - Use the **mouse wheel** or `Tab` while hovering to step cleanly between whole-window and sub-component levels.
- **Native GPU Silent MP4 Screen Recording**:
  - Press `Ctrl + Alt + R` (customizable) to select either a **whole application window** (follows window movement and auto-saves if closed) or a **free custom region**.
  - Powered by native Windows `Windows.Graphics.Capture` (GPU capture) + `D3D11 VideoProcessor` (GPU `BGRA→NV12` BT.709 conversion) + `Media Foundation` hardware H.264 encoding (with automatic software H.264 fallback), configurable `30 / 60 FPS`, optional cursor capture, and zero-conversion static-frame reuse.
  - Displays a click-through **4-strip border** and draggable **dark floating HUD pill** (timer, Pause/Resume, Stop), all protected via `WDA_EXCLUDEFROMCAPTURE` so neither HUD, border, nor mid-recording screenshot overlays ever leak into the video.
  - Automatically saves `Record_YYYYMMDD_HHMMSS.mp4` and copies the file path to the Windows clipboard via `CF_HDROP` for instant `Ctrl + V` sending in chat apps and File Explorer.
- **Precision Adjustment, Magnifier & Minimalist Brush (Screenshot)**:
  - Click a highlighted region or drag freely to enter adjustment mode with 8-way resize handles and dragging.
  - Real-time pixel dimension pill and nearest-neighbor pixel magnifier loupe (press `C` while hovering to copy the center pixel `#RRGGBB` hex color).
  - Minimalist freehand brush annotation (6 colors, 3 stroke weights, `Ctrl+Z` undo).
- **Auto-Save + Instant Clipboard Paste**: Saves native 24-bit lossless `PNG` by default (or high-quality `JPG` via Settings) to the relative `.\screenshot\` folder while writing a universal `CF_DIB` bitmap to the clipboard; silent MP4 recordings save to the same folder and copy as `CF_HDROP`.
- **Customizable Dual Hotkeys & Optional HDR Tone-Mapping**: Screenshot defaults to `Ctrl + Alt + +` (main `=/+` and numpad `+`), recording defaults to `Ctrl + Alt + R`—both freely customizable and swappable in Settings. Includes an optional on-demand DXGI HDR screen color corrector to prevent washed-out captures on Windows HDR displays.
- **Native Single-File Installer & Uninstaller**: Includes a pure C++ LZMS-compressed setup wizard (`DCscreenshotSetup.exe`, ~**372 KB**) supporting custom install directory selection, Desktop/Start Menu shortcuts, and clean uninstallation from Windows Settings → Apps (prompting whether to keep saved files).

## Controls & Shortcuts

| Action | Behavior |
| --- | --- |
| `Ctrl + Alt + +` (customizable) | Trigger screenshot capture (both main `=/+` and numpad `+` supported by default) |
| `Ctrl + Alt + R` (customizable) | Trigger silent recording selection; press again while recording to stop & save MP4 |
| Hover + Left-click | Select highlighted window/component (Screenshot) or whole window (Record) |
| Left-click & Drag | Freely draw a custom selection region (clamped to a single monitor in Record mode) |
| `Mouse Wheel` / `Tab` (Screenshot hover) | Switch between whole-window and nested sub-component levels |
| `C` (Screenshot hover) | Copy center pixel `#RRGGBB` color to clipboard |
| `B` / Brush icon (Screenshot adjust) | Toggle brush annotation (6 colors, 3 widths, `Ctrl + Z` undo) |
| `Enter` / Double-click / Confirm button | Confirm screenshot (save + clipboard) or start silent MP4 recording |
| `Esc` / Right-click | Reset selection or cancel overlay |

## Getting Started

### Option 1: Prebuilt Binaries (Recommended)
Download from the **Releases** page:
- `DCscreenshot.exe`: Standalone portable executable—double-click and run.
- `DCscreenshotSetup.exe`: Native installer with custom install path and Windows uninstaller registration.

### Option 2: Build from Source

Requirements: Windows 10 (1903+) / 11 with Visual Studio ("Desktop development with C++" workload).

```bat
_develop\build.bat
```

The build script uses relative paths exclusively and auto-discovers MSVC via `vswhere.exe`, outputting both executables to the repository root:
- `DCscreenshot.exe`
- `DCscreenshotSetup.exe`

## Project Structure

```text
DCscreenshot/
├── LICENSE                 # MITNC-1.1 license text
├── README.md               # Simplified Chinese README
├── README.en.md            # English README (this file)
├── README.ja.md            # Japanese README
├── .gitignore
└── _develop/
    ├── build.bat           # One-click relative-path build script
    ├── CMakeLists.txt      # CMake configuration (MSVC /MT static link)
    ├── resources/          # Multi-size icon, PerMonitorV2 manifest, Win32 .rc files
    ├── tools/              # Vector multi-resolution .ico generator & LZMS packer
    └── src/
        ├── common/         # Per-Monitor V2 DPI and relative-path helpers
        ├── app/            # Tray, config, hotkey, capture/HDR, window & UIA detection, overlay, settings UI
        │   └── recorder/   # Native WGC source, Media Foundation H.264 encoder, click-through HUD & session
        └── installer/      # Native installer wizard & system uninstaller
```

## License

This project is licensed under the **[MIT + No Capture License (MITNC-1.1)](LICENSE)** (`SPDX-License-Identifier: LicenseRef-MITNC-1.1`). See [LICENSE](LICENSE) for full terms.
