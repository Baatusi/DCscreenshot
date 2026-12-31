#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include "config.h"

namespace dc {

struct SettingsPatch {
    UINT hotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT hotkeyVk = VK_OEM_PLUS;
    UINT recordHotkeyModifiers = MOD_CONTROL | MOD_ALT;
    UINT recordHotkeyVk = 'R';
    std::wstring saveDir = L"screenshot";
    ImageFormat imageFormat = ImageFormat::PNG;
    int recordFps = 30;
    bool recordCursor = true;
    bool saveToFile = true;
    bool copyToClipboard = true;
    bool autostart = false;
    bool deepComponentDetect = true;
    bool hdrToneMapping = false;
    bool showBalloonOnCapture = false;
};

struct SettingsCallbacks {
    void* ctx = nullptr;
    bool (*onApplySettings)(void* ctx, const SettingsPatch& patch, std::wstring& outMessage) = nullptr;
    void (*onPauseGlobalHotkey)(void* ctx, bool paused) = nullptr;
    void (*onRequestCapture)(void* ctx) = nullptr;
    void (*onRequestRecord)(void* ctx) = nullptr;
    void (*onOpenSaveFolder)(void* ctx) = nullptr;
};

class SettingsWindow {
public:
    SettingsWindow() = default;
    ~SettingsWindow();

    void Show(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& currentCfg, const SettingsCallbacks& callbacks);
    void Close();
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
    void ReleaseGdiResources();
    void ClearControlHandles();
    void UpdateResolvedPathHint();
    void ApplyAndSave();
    void BrowseFolder();
    void SetStatusText(const std::wstring& text, bool isError);
    void CommitRecordedHotkey(bool isRecordBox, UINT mods, UINT vk);

    HINSTANCE hInst_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HWND hwnd_ = nullptr;
    SettingsCallbacks callbacks_{};

    UINT dpi_ = 96;
    HFONT fontBody_ = nullptr;
    HFONT fontBold_ = nullptr;
    HFONT fontHint_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    bool statusIsError_ = false;

    UINT editHotkeyMods_ = MOD_CONTROL | MOD_ALT;
    UINT editHotkeyVk_ = VK_OEM_PLUS;
    UINT editRecHotkeyMods_ = MOD_CONTROL | MOD_ALT;
    UINT editRecHotkeyVk_ = 'R';
    HWND recordingEditHwnd_ = nullptr;

    HWND lblSecHotkey_ = nullptr;
    HWND lblHotkey_ = nullptr;
    HWND editHotkey_ = nullptr;
    HWND btnResetHotkey_ = nullptr;
    HWND lblRecHotkey_ = nullptr;
    HWND editRecHotkey_ = nullptr;
    HWND btnResetRecHk_ = nullptr;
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
    HWND lblRecFps_ = nullptr;
    HWND comboRecFps_ = nullptr;
    HWND chkRecCursor_ = nullptr;
    HWND chkSaveFile_ = nullptr;
    HWND chkCopyClip_ = nullptr;

    HWND lblSecSys_ = nullptr;
    HWND chkAutostart_ = nullptr;
    HWND chkHdr_ = nullptr;
    HWND chkDeepUia_ = nullptr;
    HWND chkNotify_ = nullptr;

    HWND btnCaptureNow_ = nullptr;
    HWND btnRecordNow_ = nullptr;
    HWND btnSaveCfg_ = nullptr;
    HWND btnHideTray_ = nullptr;
    HWND lblStatus_ = nullptr;
    HWND lblFooterHint_ = nullptr;
};

} // namespace dc
