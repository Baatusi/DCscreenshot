#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <string>

namespace dc {

class TrayIcon {
public:
    TrayIcon() = default;
    ~TrayIcon();

    bool Init(HWND hwnd, HICON hIcon, const std::wstring& tooltip);
    void Destroy();
    void UpdateTooltip(const std::wstring& tooltip);
    void ShowBalloon(const std::wstring& title, const std::wstring& body, DWORD flags = NIIF_INFO);
    void ShowContextMenu(const std::wstring& hotkeyText, const std::wstring& recordHotkeyText,
                         bool autostartEnabled, bool isRecording);
    void ReaddIfNeeded();

    UINT TaskbarCreatedMsg() const { return taskbarCreatedMsg_; }

private:
    HWND hwnd_ = nullptr;
    HICON hIcon_ = nullptr;
    std::wstring tooltip_;
    UINT taskbarCreatedMsg_ = 0;
    bool added_ = false;
};

} // namespace dc
