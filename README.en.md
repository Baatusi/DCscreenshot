<div align="center">

# DCscreenshot

**Minimalist, Zero-Dependency, Native High-DPI Screenshot Tool for Windows**

[简体中文](README.md) · [English](README.en.md) · [日本語](README.ja.md)

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-07C160?style=flat-square)
![Language](https://img.shields.io/badge/C%2B%2B-17%20(Win32%20%2F%20GDI%2B)-00599C?style=flat-square)
![License](https://img.shields.io/badge/License-MITNC--1.1-blue?style=flat-square)
![Dependencies](https://img.shields.io/badge/Runtime%20Deps-Zero-success?style=flat-square)

</div>

---

## Overview

`DCscreenshot` is an ultra-lightweight native Windows screenshot utility inspired by WeChat Screenshot's effortless ergonomics—without needing WeChat running. Compiled as a single standalone `.exe` (~**460 KB**) with zero runtime dependencies and ~**1.5 MB** idle tray memory footprint.

## Key Features

- **Zero External Dependencies**: Written in native C++17 (Win32 + GDI+ + DWM + on-demand COM/DXGI) with static CRT linking (`/MT`). Drop the single `.exe` onto any Windows 10/11 PC and run immediately—no Python, .NET, or VC++ Redistributable required.
- **Ultra-Lightweight System Tray App**: Single-instance design that stays silently in the system tray (~1.5 MB idle RAM, 0% CPU). Toggle launch-at-startup directly in Settings without administrator privileges.
- **Native Physical Resolution & High-DPI Support**: Built with `Per-Monitor V2 DPI Awareness` for crisp scaling across `100% / 125% / 150% / 175% / 200%` and mixed-DPI multi-monitor setups, capturing true native pixels.
- **Hybrid Smart Window & Component Detection**:
  - Hover the **upper header area (title bar / tabs / address bar / toolbar) or outer frame** → highlights the **entire application window** (using `DWMWA_EXTENDED_FRAME_BOUNDS` to strip invisible drop-shadow borders).
  - Move into the **lower content body** → automatically detects **inner sub-components/panels** via Win32 child HWNDs plus an on-demand asynchronous Windows UI Automation scanner (supporting File Explorer, Chrome/Edge, Electron, and WinUI apps; torn down immediately after capture for zero idle overhead).
  - Use the **mouse wheel** or `Tab` while hovering to step cleanly between whole-window and sub-component levels.
- **Precision Adjustment, Magnifier & Minimalist Brush**:
  - Click a highlighted region or drag freely to enter adjustment mode with 8-way resize handles and dragging.
  - Real-time pixel dimension pill and nearest-neighbor pixel magnifier loupe (press `C` while hovering to copy the center pixel `#RRGGBB` hex color).
  - Minimalist freehand brush annotation (6 colors, 3 stroke weights, `Ctrl+Z` undo).
- **Auto-Save + Instant Clipboard Paste**: Saves lossless `PNG` by default (or high-quality `JPG` via Settings) to the relative `.\screenshot\` folder while simultaneously writing a universal `CF_DIB` bitmap to the Windows clipboard for instant `Ctrl+V` pasting.
- **Customizable Global Hotkey & Optional HDR Tone-Mapping**: Defaults to `Ctrl + Alt + +` (automatically binding both main `=/+` and numpad `+`), freely customizable in Settings. Includes an optional on-demand DXGI HDR screen color corrector to prevent washed-out captures on Windows HDR displays.
- **Native Single-File Installer & Uninstaller**: Includes a pure C++ setup wizard (`DCscreenshotSetup.exe`) supporting custom install directory selection, Desktop/Start Menu shortcuts, and clean uninstallation from Windows Settings → Apps (prompting whether to keep existing screenshots).

## Controls & Shortcuts

| Action | Behavior |
| --- | --- |
| `Ctrl + Alt + +` (customizable) | Trigger capture (both main `=/+` and numpad `+` supported by default) |
| Hover + Left-click | Select highlighted window/component and enter adjustment mode |
| Left-click & Drag | Freely draw a custom selection region |
| `Mouse Wheel` / `Tab` (while hovering) | Switch between whole-window and nested sub-component levels |
| `C` (while hovering) | Copy center pixel `#RRGGBB` color to clipboard |
| `B` / Brush icon (in adjustment mode) | Toggle brush annotation (6 colors, 3 widths) |
| `Ctrl + Z` | Undo last brush stroke |
| `Enter` / Double-click / Click `✓` | Confirm capture (save to disk + copy to clipboard) |
| `Esc` / Right-click | Reset selection or cancel capture |

## Getting Started

### Option 1: Prebuilt Binaries (Recommended)
Download from the **Releases** page:
- `DCscreenshot.exe`: Standalone portable executable—double-click and run.
- `DCscreenshotSetup.exe`: Native installer with custom install path and Windows uninstaller registration.

### Option 2: Build from Source

Requirements: Windows 10/11 with Visual Studio ("Desktop development with C++" workload).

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
    ├── tools/              # Vector multi-resolution .ico generator
    └── src/
        ├── common/         # Per-Monitor V2 DPI and relative-path helpers
        ├── app/            # Tray, config, hotkey, capture/HDR, window & UIA detection, overlay, settings UI
        └── installer/      # Native installer wizard & system uninstaller
```

## License

This project is licensed under the **[MIT + No Capture License (MITNC-1.1)](LICENSE)** (`SPDX-License-Identifier: LicenseRef-MITNC-1.1`). See [LICENSE](LICENSE) for full terms.
