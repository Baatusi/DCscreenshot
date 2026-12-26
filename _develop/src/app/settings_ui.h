#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <functional>
#include <string>
#include "config.h"

namespace dc {

struct SettingsCallbacks {
    std::function<bool(const AppConfig&, std::wstring& outMessage)> onApplyConfig;
    std::function<void(bool paused)> onPauseGlobalHotkey;
    std::function<void()> onRequestCapture;
    std::function<void()> onOpenSaveFolder;
};

class SettingsWindow {
public:
    SettingsWindow() = default;
    ~SettingsWindow();

    void Show(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& currentCfg, SettingsCallbacks callbacks);
    void Hide();
    void SyncFromConfig(const AppConfig& cfg);
    bool IsVisible() const;
    HWND Handle() const { return hwnd_; }

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK HotkeyEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                   UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void CreateControls();
    void LayoutControls(UINT dpi);
    void UpdateResolvedPathHint();
    void ApplyAndSave();
    void BrowseFolder();
    void SetStatusText(const std::wstring& text, bool isError);

    HINSTANCE hInst_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HWND hwnd_ = nullptr;
    SettingsCallbacks callbacks_{};
    AppConfig workingCfg_{};

    UINT dpi_ = 96;
    HFONT fontBody_ = nullptr;
    HFONT fontBold_ = nullptr;
    HFONT fontHint_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    bool statusIsError_ = false;

    // Recorded hotkey values in UI
    UINT editHotkeyMods_ = MOD_CONTROL | MOD_ALT;
    UINT editHotkeyVk_ = VK_OEM_PLUS;
    bool recordingHotkey_ = false;

    // Child control handles
    HWND lblSecHotkey_ = nullptr;
    HWND lblHotkey_ = nullptr;
    HWND editHotkey_ = nullptr;
    HWND btnResetHotkey_ = nullptr;
    HWND lblHotkeyHint_ = nullptr;

    HWND lblSecSave_ = nullptr;
    HWND lblSaveDir_ = nullptr;
    HWND editSaveDir_ = nullptr;
    HWND btnBrowseDir_ = nullptr;
    HWND btnRelDir_ = nullptr;
    HWND btnOpenDir_ = nullptr;
    HWND lblResolvedPath_ = nullptr;
    HWND lblFormat_ = nullptr;
    HWND comboFormat_ = nullptr;
    HWND chkSaveFile_ = nullptr;
    HWND chkCopyClip_ = nullptr;

    HWND lblSecSys_ = nullptr;
    HWND chkAutostart_ = nullptr;
    HWND chkHdr_ = nullptr;
    HWND chkDeepUia_ = nullptr;
    HWND chkNotify_ = nullptr;

    HWND btnCaptureNow_ = nullptr;
    HWND btnSaveCfg_ = nullptr;
    HWND btnHideTray_ = nullptr;
    HWND lblStatus_ = nullptr;
    HWND lblFooterHint_ = nullptr;
};

} // namespace dc
