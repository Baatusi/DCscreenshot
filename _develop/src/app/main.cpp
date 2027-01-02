#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <cstdio>
#include <memory>
#include <string>
#include <cwchar>

#include "../common/dpi.h"
#include "../common/path_util.h"
#include "autostart.h"
#include "config.h"
#include "hotkey.h"
#include "image_io.h"
#include "overlay.h"
#include "recorder/record_session.h"
#include "resource.h"
#include "settings_ui.h"
#include "tray.h"

namespace {

constexpr const wchar_t* kMutexName = L"Local\\DCscreenshot_SingleInstance_Mutex_v1";
constexpr const wchar_t* kHostClassName = L"DCscreenshot_MainHost_Wnd";
constexpr UINT_PTR kTimerDelayedCapture = 101;
constexpr UINT_PTR kTimerDelayedRecord  = 102;

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hostHwnd = nullptr;
    HICON hTrayIcon = nullptr;
    ULONG_PTR gdiplusToken = 0;
    bool gdiplusStarted = false;
    dc::AppConfig cfg;
    dc::TrayIcon tray;
    dc::CaptureOverlay overlay;
    dc::RecordSession recorder;
    dc::SettingsWindow settings;
    bool hotkeyPaused = false;
};

AppState g_app;

bool EnsureGdiplusStarted() {
    if (g_app.gdiplusStarted) return true;
    Gdiplus::GdiplusStartupInput gdiInput;
    if (Gdiplus::GdiplusStartup(&g_app.gdiplusToken, &gdiInput, nullptr) == Gdiplus::Ok) {
        g_app.gdiplusStarted = true;
        return true;
    }
    return false;
}

void OpenScreenshotFolder() {
    std::wstring dir = dc::ResolvePathFromExe(g_app.cfg.saveDir);
    if (!dc::EnsureDirectoryExists(dir) || !dc::IsDirectoryWritable(dir)) {
        dir = dc::GetFallbackPicturesDir();
    }
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void UpdateTrayTooltip() {
    std::wstring hk    = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    std::wstring recHk = dc::FormatHotkeyDisplay(g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
    if (g_app.recorder.IsRecording()) {
        g_app.tray.UpdateTooltip(L"DCscreenshot - 录屏中 (" + recHk + L" 停止)");
    } else {
        g_app.tray.UpdateTooltip(L"DCscreenshot (截图 " + hk + L" | 录屏 " + recHk + L")");
    }
}

void NotifyExportCompletion(const dc::ExportResult& res) {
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
}

void OnOverlayFinished(void*, bool confirmed, bool asyncSaveStarted,
                       const dc::ExportResult& immediateRes,
                       COLORREF brushColor, int brushSizeIdx) {
    if (g_app.cfg.brushColor != brushColor || g_app.cfg.brushSizeIndex != brushSizeIdx) {
        g_app.cfg.brushColor = brushColor;
        g_app.cfg.brushSizeIndex = brushSizeIdx;
        dc::SaveConfig(g_app.cfg);
    }
    if (!asyncSaveStarted) {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    }
    if (confirmed && !asyncSaveStarted) {
        NotifyExportCompletion(immediateRes);
    }
}

void OnRecordSelectFinished(void*, const dc::RecordSelectResult& sel) {
    if (!sel.confirmed) {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        return;
    }

    dc::RecordStartParams params{};
    params.targetWindow      = sel.targetWindow;
    params.targetMonitor     = sel.targetMonitor;
    params.screenRect        = sel.screenRect;
    params.cropRectInMonitor = sel.cropRectInMonitor;

    std::wstring err;
    if (!g_app.recorder.Start(g_app.hInst, g_app.hostHwnd, WM_APP_RECORD_DONE, params, g_app.cfg, err)) {
        g_app.tray.ShowBalloon(L"DCscreenshot 录屏失败", err.empty() ? L"无法启动原生录屏。" : err, NIIF_ERROR);
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        return;
    }
    UpdateTrayTooltip();
}

void StartCaptureNow() {
    KillTimer(g_app.hostHwnd, kTimerDelayedCapture);
    KillTimer(g_app.hostHwnd, kTimerDelayedRecord);
    if (g_app.overlay.IsActive()) return;
    if (!EnsureGdiplusStarted()) return;
    g_app.overlay.Start(g_app.hInst, g_app.hostHwnd, g_app.cfg, OnOverlayFinished, nullptr,
                        g_app.recorder.IsRecording());
}

void StartRecordSelectNow() {
    KillTimer(g_app.hostHwnd, kTimerDelayedCapture);
    KillTimer(g_app.hostHwnd, kTimerDelayedRecord);
    if (g_app.recorder.IsRecording()) {
        g_app.recorder.RequestStop();
        return;
    }
    if (g_app.overlay.IsRecordSelectMode()) {
        g_app.overlay.Cancel();
        return;
    }
    if (g_app.overlay.IsActive()) return;
    if (!EnsureGdiplusStarted()) return;
    g_app.overlay.StartForRecord(g_app.hInst, g_app.hostHwnd, g_app.cfg, OnRecordSelectFinished, nullptr,
                                 false);
}

void TriggerCapture(bool hideSettingsFirst) {
    if (g_app.overlay.IsActive()) return;
    if (hideSettingsFirst && g_app.settings.IsVisible()) {
        g_app.settings.Close();
        SetTimer(g_app.hostHwnd, kTimerDelayedCapture, 160, nullptr);
    } else {
        StartCaptureNow();
    }
}

void TriggerRecord(bool hideSettingsFirst) {
    if (g_app.recorder.IsRecording()) {
        g_app.recorder.RequestStop();
        return;
    }
    if (g_app.overlay.IsRecordSelectMode()) {
        g_app.overlay.Cancel();
        return;
    }
    if (g_app.overlay.IsActive()) return;
    if (hideSettingsFirst && g_app.settings.IsVisible()) {
        g_app.settings.Close();
        SetTimer(g_app.hostHwnd, kTimerDelayedRecord, 160, nullptr);
    } else {
        StartRecordSelectNow();
    }
}

void OnPauseHotkeyCallback(void*, bool paused) {
    g_app.hotkeyPaused = paused;
    if (paused) {
        dc::UnregisterAppHotkeys(g_app.hostHwnd);
        dc::UnregisterRecordHotkeys(g_app.hostHwnd);
    } else {
        dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
        dc::RegisterRecordHotkeys(g_app.hostHwnd, g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
    }
}

void OnRequestCaptureCallback(void*) {
    TriggerCapture(true);
}

void OnRequestRecordCallback(void*) {
    TriggerRecord(true);
}

void OnOpenSaveFolderCallback(void*) {
    OpenScreenshotFolder();
}

bool OnApplySettingsCallback(void*, const dc::SettingsPatch& patch, std::wstring& outMsg) {
    g_app.hotkeyPaused = false;
    // BUG-09: Unregister BOTH screenshot and record hotkeys first so swapping them never self-collides!
    dc::UnregisterAppHotkeys(g_app.hostHwnd);
    dc::UnregisterRecordHotkeys(g_app.hostHwnd);

    // 1. Register screenshot hotkey
    auto st = dc::RegisterAppHotkeys(g_app.hostHwnd, patch.hotkeyModifiers, patch.hotkeyVk);
    bool hkOk = st.primaryOk || (st.secondaryRegistered && st.secondaryOk);
    if (!hkOk) {
        dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
        dc::RegisterRecordHotkeys(g_app.hostHwnd, g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
        outMsg = L"截图快捷键 " + dc::FormatHotkeyDisplay(patch.hotkeyModifiers, patch.hotkeyVk) +
                 L" 已被其他程序占用，请更换其他组合键。";
        return false;
    }

    // 2. Register record hotkey
    auto rst = dc::RegisterRecordHotkeys(g_app.hostHwnd, patch.recordHotkeyModifiers, patch.recordHotkeyVk);
    bool recHkOk = rst.primaryOk || (rst.secondaryRegistered && rst.secondaryOk);
    if (!recHkOk) {
        dc::UnregisterAppHotkeys(g_app.hostHwnd);
        dc::UnregisterRecordHotkeys(g_app.hostHwnd);
        dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
        dc::RegisterRecordHotkeys(g_app.hostHwnd, g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
        outMsg = L"录屏快捷键 " + dc::FormatHotkeyDisplay(patch.recordHotkeyModifiers, patch.recordHotkeyVk) +
                 L" 已被其他程序占用，请更换其他组合键。";
        return false;
    }

    // 3. Apply autostart registry
    bool autoOk = dc::SetAutostartEnabled(patch.autostart);

    // 4. Merge ONLY settings-UI fields onto live g_app.cfg (B6: preserves brushColor/brushSizeIndex!)
    g_app.cfg.hotkeyModifiers       = patch.hotkeyModifiers;
    g_app.cfg.hotkeyVk              = patch.hotkeyVk;
    g_app.cfg.recordHotkeyModifiers = patch.recordHotkeyModifiers;
    g_app.cfg.recordHotkeyVk        = patch.recordHotkeyVk;
    g_app.cfg.saveDir               = patch.saveDir;
    g_app.cfg.imageFormat           = patch.imageFormat;
    g_app.cfg.recordFps             = patch.recordFps;
    g_app.cfg.recordCursor          = patch.recordCursor;
    g_app.cfg.saveToFile            = patch.saveToFile;
    g_app.cfg.copyToClipboard       = patch.copyToClipboard;
    g_app.cfg.deepComponentDetect   = patch.deepComponentDetect;
    g_app.cfg.hdrToneMapping        = patch.hdrToneMapping;
    g_app.cfg.showBalloonOnCapture  = patch.showBalloonOnCapture;
    g_app.cfg.autostart             = dc::IsAutostartEnabled();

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

    std::wstring hkName    = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    std::wstring recHkName = dc::FormatHotkeyDisplay(g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
    outMsg = L"已生效！截图：" + hkName + L"  ·  录屏：" + recHkName;
    return true;
}

void ShowSettingsWindow() {
    dc::SettingsCallbacks cbs{};
    cbs.ctx                 = nullptr;
    cbs.onApplySettings     = OnApplySettingsCallback;
    cbs.onPauseGlobalHotkey = OnPauseHotkeyCallback;
    cbs.onRequestCapture    = OnRequestCaptureCallback;
    cbs.onRequestRecord     = OnRequestRecordCallback;
    cbs.onOpenSaveFolder    = OnOpenSaveFolderCallback;
    g_app.settings.Show(g_app.hInst, g_app.hostHwnd, g_app.cfg, cbs);
}

LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg != 0 && msg == g_app.tray.TaskbarCreatedMsg()) {
        g_app.tray.ReaddIfNeeded();
        return 0;
    }

    switch (msg) {
        case WM_HOTKEY:
            if (!g_app.hotkeyPaused) {
                if (wParam == dc::HOTKEY_ID_PRIMARY || wParam == dc::HOTKEY_ID_SECONDARY) {
                    TriggerCapture(true);
                } else if (wParam == dc::HOTKEY_ID_RECORD_PRIMARY || wParam == dc::HOTKEY_ID_RECORD_SECONDARY) {
                    TriggerRecord(true);
                }
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerDelayedCapture) {
                KillTimer(hwnd, kTimerDelayedCapture);
                StartCaptureNow();
                return 0;
            }
            if (wParam == kTimerDelayedRecord) {
                KillTimer(hwnd, kTimerDelayedRecord);
                StartRecordSelectNow();
                return 0;
            }
            break;

        case WM_APP_SHOW_SETTINGS:
            ShowSettingsWindow();
            return 0;

        case WM_APP_START_CAPTURE:
            TriggerCapture(true);
            return 0;

        case WM_APP_START_RECORD:
            TriggerRecord(true);
            return 0;

        case WM_APP_SAVE_DONE: {
            std::unique_ptr<dc::ExportResult> res(reinterpret_cast<dc::ExportResult*>(lParam));
            if (res) {
                NotifyExportCompletion(*res);
            }
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            return 0;
        }

        case WM_APP_RECORD_DONE: {
            std::unique_ptr<dc::RecordResult> res(reinterpret_cast<dc::RecordResult*>(lParam));
            // BUG-03: Ignore stale completion messages from an earlier session so a newer recording is never killed
            const uint64_t msgSessionId = static_cast<uint64_t>(wParam);
            if (msgSessionId != 0 && msgSessionId != g_app.recorder.CurrentSessionId()) {
                return 0;
            }
            g_app.recorder.CompleteStopAndJoin(2000);
            UpdateTrayTooltip();

            if (res) {
                if (res->ok) {
                    bool copied = false;
                    if (g_app.cfg.copyToClipboard) {
                        copied = dc::CopyFilePathToClipboard(res->savedPath, hwnd);
                    }
                    if (res->usedFallbackDir) {
                        g_app.tray.ShowBalloon(
                            L"DCscreenshot 录屏保存位置提示",
                            L"当前目录无写权限，MP4 已自动保存至：\n" + res->savedPath,
                            NIIF_WARNING);
                    } else if (g_app.cfg.showBalloonOnCapture || res->windowClosedAutoStop) {
                        wchar_t durBuf[32]{};
                        double sec = static_cast<double>(res->durationMs) / 1000.0;
                        swprintf_s(durBuf, L"%.1fs", sec);
                        std::wstring body = std::wstring(copied ? L"已复制文件到剪贴板（可直接 Ctrl+V 发送），" : L"") +
                                            L"时长 " + durBuf + L"：\n" + res->savedPath;
                        g_app.tray.ShowBalloon(
                            res->windowClosedAutoStop ? L"目标窗口关闭，录屏已自动保存" : L"录屏完成",
                            body, NIIF_INFO);
                    }
                } else if (!res->errorMessage.empty()) {
                    g_app.tray.ShowBalloon(L"DCscreenshot 录屏提示", res->errorMessage, NIIF_WARNING);
                }
            }
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            return 0;
        }

        case WM_APP_QUIT:
            DestroyWindow(hwnd);
            return 0;

        case WM_APP_TRAY:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                std::wstring hk    = dc::FormatHotkeyDisplay(g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
                std::wstring recHk = dc::FormatHotkeyDisplay(g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
                g_app.tray.ShowContextMenu(hk, recHk, dc::IsAutostartEnabled(), g_app.recorder.IsRecording());
            } else if (lParam == WM_LBUTTONDBLCLK) {
                ShowSettingsWindow();
            }
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDM_TRAY_CAPTURE:
                    TriggerCapture(true);
                    return 0;
                case IDM_TRAY_RECORD:
                    TriggerRecord(true);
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
            // Long recordings need time to flush the encoder and write the MP4 index (moov); the process
            // exits right after this, so an early timeout would leave an unplayable file.
            g_app.recorder.CompleteStopAndJoin(15000);
            g_app.settings.Close();
            dc::UnregisterAppHotkeys(hwnd);
            dc::UnregisterRecordHotkeys(hwnd);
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

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    const DWORD mutexErr = GetLastError();
    if (mutexErr == ERROR_ALREADY_EXISTS || mutexErr == ERROR_ACCESS_DENIED) {
        HWND existing = FindWindowW(kHostClassName, nullptr);
        if (existing) {
            PostMessageW(existing, isQuitCmd ? WM_APP_QUIT : WM_APP_SHOW_SETTINGS, 0, 0);
        }
        if (hMutex) CloseHandle(hMutex);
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
        if (SUCCEEDED(hrCom)) CoUninitialize();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    int iconCx = GetSystemMetrics(SM_CXSMICON);
    int iconCy = GetSystemMetrics(SM_CYSMICON);
    g_app.hTrayIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, iconCx, iconCy, LR_DEFAULTCOLOR));

    g_app.tray.Init(g_app.hostHwnd, g_app.hTrayIcon, L"DCscreenshot");
    UpdateTrayTooltip();

    auto hkStatus    = dc::RegisterAppHotkeys(g_app.hostHwnd, g_app.cfg.hotkeyModifiers, g_app.cfg.hotkeyVk);
    auto recHkStatus = dc::RegisterRecordHotkeys(g_app.hostHwnd, g_app.cfg.recordHotkeyModifiers, g_app.cfg.recordHotkeyVk);
    bool hkOk        = hkStatus.primaryOk || (hkStatus.secondaryRegistered && hkStatus.secondaryOk);
    bool recHkOk     = recHkStatus.primaryOk || (recHkStatus.secondaryRegistered && recHkStatus.secondaryOk);

    if (!isAutostart) {
        ShowSettingsWindow();
    } else if (!hkOk || !recHkOk) {
        g_app.tray.ShowBalloon(
            L"DCscreenshot 快捷键冲突",
            L"部分快捷键已被其他程序占用，请双击托盘图标重新设置。",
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

    dc::WaitForPendingSaves(4000);

    if (g_app.hTrayIcon) {
        DestroyIcon(g_app.hTrayIcon);
        g_app.hTrayIcon = nullptr;
    }
    if (g_app.gdiplusStarted) {
        Gdiplus::GdiplusShutdown(g_app.gdiplusToken);
        g_app.gdiplusStarted = false;
    }
    if (SUCCEEDED(hrCom)) CoUninitialize();
    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return static_cast<int>(msg.wParam);
}
