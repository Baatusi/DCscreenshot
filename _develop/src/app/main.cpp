#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <string>
#include <cwchar>

#include "../common/dpi.h"
#include "../common/path_util.h"
#include "autostart.h"
#include "config.h"
#include "hotkey.h"
#include "overlay.h"
#include "resource.h"
#include "settings_ui.h"
#include "tray.h"

namespace {

constexpr const wchar_t* kMutexName = L"Local\\DCscreenshot_SingleInstance_Mutex_v1";
constexpr const wchar_t* kHostClassName = L"DCscreenshot_MainHost_Wnd";
constexpr UINT_PTR kTimerDelayedCapture = 101;

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hostHwnd = nullptr;
    HICON hTrayIcon = nullptr;
    dc::AppConfig cfg;
    dc::TrayIcon tray;
    dc::CaptureOverlay overlay;
    dc::SettingsWindow settings;
    bool hotkeyPaused = false;
};

AppState g_app;

void OpenScreenshotFolder() {
    std::wstring dir = dc::ResolvePathFromExe(g_app.cfg.saveDir);
    if (!dc::IsDirectoryWritable(dir)) {
        dir = dc::GetFallbackPicturesDir();
    } else {
        dc::EnsureDirectoryExists(dir);
    }
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void UpdateTrayTooltip() {
    std::wstring hk = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    g_app.tray.UpdateTooltip(L"DCscreenshot (" + hk + L")");
}

void StartCaptureNow() {
    if (g_app.overlay.IsActive()) return;

    g_app.overlay.Start(
        g_app.hInst,
        g_app.hostHwnd,
        g_app.cfg,
        [](bool confirmed, const dc::ExportResult& res, COLORREF brushColor, int brushSizeIdx) {
            if (g_app.cfg.brushColor != brushColor || g_app.cfg.brushSizeIndex != brushSizeIdx) {
                g_app.cfg.brushColor = brushColor;
                g_app.cfg.brushSizeIndex = brushSizeIdx;
                dc::SaveConfig(g_app.cfg);
            }
            // Release transient capture working set pages back to Windows so tray RAM stays minimal
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            if (!confirmed) return;

            if (res.usedFallbackDir && res.savedFile) {
                g_app.tray.ShowBalloon(
                    L"DCscreenshot 保存位置提示",
                    L"当前程序目录无写权限，截图已自动保存至：\n" + res.savedPath,
                    NIIF_WARNING);
            } else if (g_app.cfg.showBalloonOnCapture) {
                std::wstring body;
                if (res.savedFile && res.copiedClipboard) {
                    body = L"已复制剪贴板并保存至：\n" + res.savedPath;
                } else if (res.copiedClipboard) {
                    body = L"截图已复制到剪贴板，可直接 Ctrl+V 粘贴。";
                } else if (res.savedFile) {
                    body = L"已保存至：\n" + res.savedPath;
                }
                if (!body.empty()) {
                    g_app.tray.ShowBalloon(L"截图完成", body, NIIF_INFO);
                }
            }
        });
}

void TriggerCapture(bool hideSettingsFirst) {
    if (g_app.overlay.IsActive()) return;
    if (hideSettingsFirst && g_app.settings.IsVisible()) {
        g_app.settings.Hide();
        // Brief pause so DWM finishes hiding the settings window before grabbing the desktop
        SetTimer(g_app.hostHwnd, kTimerDelayedCapture, 160, nullptr);
    } else {
        StartCaptureNow();
    }
}

void ShowSettingsWindow() {
    dc::SettingsCallbacks cbs{};
    cbs.onPauseGlobalHotkey = [](bool paused) {
        g_app.hotkeyPaused = paused;
        if (paused) {
            dc::UnregisterAppHotkeys(g_app.hostHwnd);
        } else {
            dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
        }
    };
    cbs.onRequestCapture = []() {
        TriggerCapture(true);
    };
    cbs.onOpenSaveFolder = []() {
        OpenScreenshotFolder();
    };
    cbs.onApplyConfig = [](const dc::AppConfig& next, std::wstring& outMsg) -> bool {
        // 1. Register new hotkey
        auto st = dc::RegisterAppHotkeys(g_app.hostHwnd, next.hotkeyModifiers, next.hotkeyVk);
        bool hkOk = st.primaryOk || (st.secondaryRegistered && st.secondaryOk);
        if (!hkOk) {
            // Restore old hotkey on conflict
            dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
            outMsg = L"快捷键 " + dc::FormatHotkeyDisplay(next.hotkeyModifiers, next.hotkeyVk) +
                     L" 已被其他程序占用，请更换其他组合键。";
            return false;
        }

        // 2. Apply autostart registry
        bool autoOk = dc::SetAutostartEnabled(next.autostart);

        // 3. Persist config.ini
        g_app.cfg = next;
        g_app.cfg.autostart = dc::IsAutostartEnabled();
        bool saveOk = dc::SaveConfig(g_app.cfg);
        UpdateTrayTooltip();

        if (!autoOk) {
            outMsg = L"快捷键已生效，但写入开机自启注册表失败。";
            return false;
        }
        if (!saveOk) {
            outMsg = L"快捷键已生效，但配置文件写入失败（目录可能无写权限）。";
            return false;
        }

        std::wstring hkName = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
        outMsg = L"设置已保存并生效！当前快捷键：" + hkName;
        return true;
    };

    g_app.settings.Show(g_app.hInst, g_app.hostHwnd, g_app.cfg, std::move(cbs));
}

LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg != 0 && msg == g_app.tray.TaskbarCreatedMsg()) {
        g_app.tray.ReaddIfNeeded();
        return 0;
    }

    switch (msg) {
        case WM_HOTKEY:
            if (!g_app.hotkeyPaused &&
                (wParam == dc::HOTKEY_ID_PRIMARY || wParam == dc::HOTKEY_ID_SECONDARY)) {
                TriggerCapture(true);
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerDelayedCapture) {
                KillTimer(hwnd, kTimerDelayedCapture);
                StartCaptureNow();
                return 0;
            }
            break;

        case WM_APP_SHOW_SETTINGS:
            ShowSettingsWindow();
            return 0;

        case WM_APP_START_CAPTURE:
            TriggerCapture(true);
            return 0;

        case WM_APP_QUIT:
            DestroyWindow(hwnd);
            return 0;

        case WM_APP_TRAY:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                std::wstring hk = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
                g_app.tray.ShowContextMenu(hk, dc::IsAutostartEnabled());
            } else if (lParam == WM_LBUTTONDBLCLK) {
                ShowSettingsWindow();
            }
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDM_TRAY_CAPTURE:
                    TriggerCapture(true);
                    return 0;
                case IDM_TRAY_OPEN_DIR:
                    OpenScreenshotFolder();
                    return 0;
                case IDM_TRAY_SETTINGS:
                    ShowSettingsWindow();
                    return 0;
                case IDM_TRAY_AUTOSTART: {
                    bool nextState = !dc::IsAutostartEnabled();
                    dc::SetAutostartEnabled(nextState);
                    g_app.cfg.autostart = dc::IsAutostartEnabled();
                    dc::SaveConfig(g_app.cfg);
                    g_app.settings.SyncFromConfig(g_app.cfg);
                    return 0;
                }
                case IDM_TRAY_EXIT:
                    DestroyWindow(hwnd);
                    return 0;
                default:
                    break;
            }
            break;

        case WM_DESTROY:
            g_app.overlay.Cancel();
            dc::UnregisterAppHotkeys(hwnd);
            g_app.tray.Destroy();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool HasCommandFlag(const wchar_t* cmdLine, const wchar_t* flag) {
    return cmdLine && wcsstr(cmdLine, flag) != nullptr;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    dc::EnablePerMonitorV2Dpi();

    const bool isAutostart = HasCommandFlag(lpCmdLine, L"--autostart") || HasCommandFlag(lpCmdLine, L"--silent");
    const bool isQuitCmd   = HasCommandFlag(lpCmdLine, L"--quit");

    // Single-instance check
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kHostClassName, nullptr);
        if (existing) {
            PostMessageW(existing, isQuitCmd ? WM_APP_QUIT : WM_APP_SHOW_SETTINGS, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }
    if (isQuitCmd) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    Gdiplus::GdiplusStartupInput gdiInput;
    ULONG_PTR gdiToken = 0;
    Gdiplus::GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    g_app.hInst = hInstance;
    g_app.cfg = dc::LoadConfig();
    if (!dc::ConfigFileExists()) {
        dc::SaveConfig(g_app.cfg);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HostWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kHostClassName;
    RegisterClassExW(&wc);

    g_app.hostHwnd = CreateWindowExW(
        0, kHostClassName, L"DCscreenshot Host",
        0, 0, 0, 0, 0,
        nullptr, nullptr, hInstance, nullptr);

    if (!g_app.hostHwnd) {
        Gdiplus::GdiplusShutdown(gdiToken);
        if (SUCCEEDED(hrCom)) CoUninitialize();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    int iconCx = GetSystemMetrics(SM_CXSMICON);
    int iconCy = GetSystemMetrics(SM_CYSMICON);
    g_app.hTrayIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, iconCx, iconCy, LR_DEFAULTCOLOR));

    std::wstring hkText = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    g_app.tray.Init(g_app.hostHwnd, g_app.hTrayIcon, L"DCscreenshot (" + hkText + L")");

    auto hkStatus = dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    bool hkOk = hkStatus.primaryOk || (hkStatus.secondaryRegistered && hkStatus.secondaryOk);

    if (!isAutostart) {
        // Manual launch opens compact Settings window (closing it hides to tray)
        ShowSettingsWindow();
    } else if (!hkOk) {
        g_app.tray.ShowBalloon(
            L"DCscreenshot 快捷键冲突",
            L"快捷键 " + hkText + L" 已被其他程序占用，请双击托盘图标修改。",
            NIIF_WARNING);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (g_app.settings.Handle() && IsWindowVisible(g_app.settings.Handle()) &&
            IsDialogMessageW(g_app.settings.Handle(), &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_app.hTrayIcon) {
        DestroyIcon(g_app.hTrayIcon);
        g_app.hTrayIcon = nullptr;
    }
    Gdiplus::GdiplusShutdown(gdiToken);
    if (SUCCEEDED(hrCom)) CoUninitialize();
    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return static_cast<int>(msg.wParam);
}
