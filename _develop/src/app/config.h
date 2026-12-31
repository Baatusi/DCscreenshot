#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace dc {

enum class ImageFormat {
    PNG = 0,
    JPG = 1
};

struct AppConfig {
    // Screenshot hotkey (default: Ctrl + Alt + '+')
    UINT hotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT hotkeyVk = VK_OEM_PLUS; // Also auto-binds VK_ADD when VK_OEM_PLUS or VK_ADD

    // Silent screen recording hotkey (default: Ctrl + Alt + R)
    UINT recordHotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT recordHotkeyVk = 'R';

    // Relative by default: .\screenshot
    std::wstring saveDir = L"screenshot";
    ImageFormat imageFormat = ImageFormat::PNG;
    int jpgQuality = 95;

    // Silent MP4 recording options
    int recordFps = 30;       // 30 or 60
    bool recordCursor = true; // Capture mouse cursor in MP4

    bool saveToFile = true;
    bool copyToClipboard = true;
    bool autostart = false;
    bool hdrToneMapping = false;
    bool deepComponentDetect = true;
    bool showBalloonOnCapture = false;

    // Last used brush preferences (persisted cleanly)
    COLORREF brushColor = RGB(255, 59, 48); // Vivid Red
    int brushSizeIndex = 1;                 // 0=thin, 1=medium, 2=thick
};

std::wstring GetConfigFilePath();
AppConfig LoadConfig();
bool SaveConfig(const AppConfig& cfg);
bool ConfigFileExists();

} // namespace dc
