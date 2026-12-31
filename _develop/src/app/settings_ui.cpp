#include "settings_ui.h"
#include "hotkey.h"
#include "resource.h"
#include "../common/dpi.h"
#include "../common/path_util.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace dc {

namespace {

constexpr const wchar_t* kSettingsClassName = L"DCscreenshot_Settings_Wnd";
constexpr COLORREF kWindowBgColor   = RGB(248, 249, 251);
constexpr COLORREF kAccentTextColor = RGB(7, 160, 80);
constexpr COLORREF kMutedTextColor  = RGB(108, 117, 130);
constexpr COLORREF kErrorTextColor  = RGB(214, 48, 49);

constexpr int kClientW_Dp = 568;
constexpr int kClientH_Dp = 602;

std::wstring GetControlText(HWND h) {
    int len = GetWindowTextLengthW(h);
    if (len <= 0) return L"";
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(h, buf.data(), len + 1);
    buf.resize(static_cast<size_t>(len));
    return buf;
}

bool IsAllowedSingleKey(UINT vk) {
    return (vk >= VK_F1 && vk <= VK_F24) || vk == VK_SNAPSHOT || vk == VK_PAUSE || vk == VK_INSERT;
}

UINT QueryCurrentModifiers() {
    UINT mods = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000)    mods |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) & 0x8000)   mods |= MOD_SHIFT;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) mods |= MOD_WIN;
    return mods;
}

} // namespace

SettingsWindow::~SettingsWindow() {
    Close();
}

void SettingsWindow::ReleaseGdiResources() {
    if (fontBody_) { DeleteObject(fontBody_); fontBody_ = nullptr; }
    if (fontBold_) { DeleteObject(fontBold_); fontBold_ = nullptr; }
    if (fontHint_) { DeleteObject(fontHint_); fontHint_ = nullptr; }
    if (bgBrush_)  { DeleteObject(bgBrush_);  bgBrush_  = nullptr; }
}

void SettingsWindow::ClearControlHandles() {
    lblSecHotkey_ = lblHotkey_ = editHotkey_ = btnResetHotkey_ = nullptr;
    lblRecHotkey_ = editRecHotkey_ = btnResetRecHk_ = lblHotkeyHint_ = nullptr;
    lblSecSave_ = lblSaveDir_ = editSaveDir_ = btnBrowseDir_ = btnRelDir_ = btnOpenDir_ = nullptr;
    lblResolvedPath_ = lblFormat_ = comboFormat_ = lblRecFps_ = comboRecFps_ = chkRecCursor_ = nullptr;
    chkSaveFile_ = chkCopyClip_ = nullptr;
    lblSecSys_ = chkAutostart_ = chkHdr_ = chkDeepUia_ = chkNotify_ = nullptr;
    btnCaptureNow_ = btnRecordNow_ = btnSaveCfg_ = btnHideTray_ = lblStatus_ = lblFooterHint_ = nullptr;
}

void SettingsWindow::Show(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& currentCfg, const SettingsCallbacks& callbacks) {
    hInst_ = hInst;
    ownerHwnd_ = ownerHwnd;
    callbacks_ = callbacks;

    if (hwnd_ && IsWindow(hwnd_)) {
        SyncFromConfig(currentCfg);
        ShowWindow(hwnd_, SW_RESTORE);
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        return;
    }

    WNDCLASSEXW wc{};
    if (!GetClassInfoExW(hInst_, kSettingsClassName, &wc)) {
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hIcon = static_cast<HICON>(LoadImageW(hInst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        wc.hIconSm = static_cast<HICON>(LoadImageW(hInst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kSettingsClassName;
        RegisterClassExW(&wc);
    }

    if (!bgBrush_) {
        bgBrush_ = CreateSolidBrush(kWindowBgColor);
    }

    POINT pt{};
    GetCursorPos(&pt);
    UINT initDpi = GetMonitorDpiAtPoint(pt);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{ 0, 0, ScalePx(kClientW_Dp, initDpi), ScalePx(kClientH_Dp, initDpi) };
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, initDpi);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    int posX = CW_USEDEFAULT, posY = CW_USEDEFAULT;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        posX = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - winW) / 2;
        posY = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - winH) / 2;
    }

    hwnd_ = CreateWindowExW(
        0,
        kSettingsClassName,
        L"DCscreenshot 设置",
        style,
        posX, posY, winW, winH,
        nullptr, nullptr, hInst_, this);

    if (hwnd_) {
        SyncFromConfig(currentCfg);
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        SetForegroundWindow(hwnd_);
    } else {
        ReleaseGdiResources();
    }
}

void SettingsWindow::Close() {
    if (recordingEditHwnd_) {
        recordingEditHwnd_ = nullptr;
        if (callbacks_.onPauseGlobalHotkey) {
            callbacks_.onPauseGlobalHotkey(callbacks_.ctx, false);
        }
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    ClearControlHandles();
    ReleaseGdiResources();
}

bool SettingsWindow::IsVisible() const {
    return hwnd_ != nullptr && IsWindow(hwnd_) && IsWindowVisible(hwnd_);
}

void SettingsWindow::SyncFromConfig(const AppConfig& cfg) {
    editHotkeyMods_    = cfg.hotkeyModifiers;
    editHotkeyVk_      = (cfg.hotkeyVk == VK_ADD) ? VK_OEM_PLUS : cfg.hotkeyVk;
    editRecHotkeyMods_ = cfg.recordHotkeyModifiers;
    editRecHotkeyVk_   = (cfg.recordHotkeyVk == VK_ADD) ? VK_OEM_PLUS : cfg.recordHotkeyVk;
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    SetWindowTextW(editHotkey_, FormatHotkeyDisplay(editHotkeyMods_, editHotkeyVk_).c_str());
    SetWindowTextW(editRecHotkey_, FormatHotkeyDisplay(editRecHotkeyMods_, editRecHotkeyVk_).c_str());
    SetWindowTextW(editSaveDir_, cfg.saveDir.c_str());
    SendMessageW(comboFormat_, CB_SETCURSEL, (cfg.imageFormat == ImageFormat::JPG) ? 1 : 0, 0);
    SendMessageW(comboRecFps_, CB_SETCURSEL, (cfg.recordFps >= 50) ? 1 : 0, 0);
    SendMessageW(chkRecCursor_, BM_SETCHECK, cfg.recordCursor ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkSaveFile_, BM_SETCHECK, cfg.saveToFile ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkCopyClip_, BM_SETCHECK, cfg.copyToClipboard ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkAutostart_, BM_SETCHECK, cfg.autostart ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkDeepUia_, BM_SETCHECK, cfg.deepComponentDetect ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkHdr_, BM_SETCHECK, cfg.hdrToneMapping ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkNotify_, BM_SETCHECK, cfg.showBalloonOnCapture ? BST_CHECKED : BST_UNCHECKED, 0);
    UpdateResolvedPathHint();
}

void SettingsWindow::CommitRecordedHotkey(bool isRecordBox, UINT mods, UINT vk) {
    if (vk == VK_ADD) vk = VK_OEM_PLUS;
    if (isRecordBox) {
        editRecHotkeyMods_ = mods;
        editRecHotkeyVk_ = vk;
        SetWindowTextW(editRecHotkey_, FormatHotkeyDisplay(mods, vk).c_str());
    } else {
        editHotkeyMods_ = mods;
        editHotkeyVk_ = vk;
        SetWindowTextW(editHotkey_, FormatHotkeyDisplay(mods, vk).c_str());
    }
    recordingEditHwnd_ = nullptr;
    if (callbacks_.onPauseGlobalHotkey) {
        callbacks_.onPauseGlobalHotkey(callbacks_.ctx, false);
    }
    SetStatusText(L"已录入快捷键，请点击「保存并应用」使其生效。", false);
    if (btnSaveCfg_) SetFocus(btnSaveCfg_);
}

LRESULT CALLBACK SettingsWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SettingsWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SettingsWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->WndProc(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK SettingsWindow::HotkeyEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                        UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* self = reinterpret_cast<SettingsWindow*>(dwRefData);
    const bool isRecBox = (hwnd == self->editRecHotkey_);

    switch (msg) {
        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS;

        case WM_SETFOCUS:
            self->recordingEditHwnd_ = hwnd;
            if (self->callbacks_.onPauseGlobalHotkey) {
                self->callbacks_.onPauseGlobalHotkey(self->callbacks_.ctx, true);
            }
            SetWindowTextW(hwnd, L"请按下组合快捷键...");
            break;

        case WM_KILLFOCUS:
            if (self->recordingEditHwnd_ == hwnd) {
                self->recordingEditHwnd_ = nullptr;
                UINT m = isRecBox ? self->editRecHotkeyMods_ : self->editHotkeyMods_;
                UINT k = isRecBox ? self->editRecHotkeyVk_   : self->editHotkeyVk_;
                SetWindowTextW(hwnd, FormatHotkeyDisplay(m, k).c_str());
                if (self->callbacks_.onPauseGlobalHotkey) {
                    self->callbacks_.onPauseGlobalHotkey(self->callbacks_.ctx, false);
                }
            }
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            UINT vk = static_cast<UINT>(wParam);
            if (vk == VK_ESCAPE) {
                SetFocus(self->hwnd_);
                return 0;
            }
            if (vk == VK_TAB) {
                break;
            }
            UINT mods = QueryCurrentModifiers();
            if (IsModifierOnlyKey(vk)) {
                std::wstring preview = FormatHotkeyDisplay(mods, 0);
                if (!preview.empty()) preview += L" + ...";
                SetWindowTextW(hwnd, preview.c_str());
                return 0;
            }
            if (mods == 0 && !IsAllowedSingleKey(vk)) {
                self->SetStatusText(L"请搭配 Ctrl / Alt / Shift 等修饰键，或使用 F1~F12 / PrintScreen。", true);
                return 0;
            }
            self->CommitRecordedHotkey(isRecBox, mods, vk);
            return 0;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP: {
            UINT vk = static_cast<UINT>(wParam);
            if (self->recordingEditHwnd_ == hwnd && vk == VK_SNAPSHOT) {
                self->CommitRecordedHotkey(isRecBox, QueryCurrentModifiers(), VK_SNAPSHOT);
                return 0;
            }
            break;
        }

        case WM_CHAR:
        case WM_SYSCHAR:
            return 0;

        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, HotkeyEditSubclassProc, uIdSubclass);
            break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void SettingsWindow::CreateControls() {
    auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int id) -> HWND {
        return CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
                               0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst_, nullptr);
    };

    lblSecHotkey_   = mk(L"STATIC", L"快捷键设置", 0, 0, 0);
    lblHotkey_      = mk(L"STATIC", L"截图快捷键：", SS_CENTERIMAGE, 0, 0);
    editHotkey_     = mk(L"EDIT",   L"", ES_READONLY | ES_CENTER | WS_TABSTOP, WS_EX_CLIENTEDGE, IDC_EDIT_HOTKEY);
    btnResetHotkey_ = mk(L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_RESET_HOTKEY);

    lblRecHotkey_   = mk(L"STATIC", L"录屏快捷键：", SS_CENTERIMAGE, 0, 0);
    editRecHotkey_  = mk(L"EDIT",   L"", ES_READONLY | ES_CENTER | WS_TABSTOP, WS_EX_CLIENTEDGE, IDC_EDIT_REC_HOTKEY);
    btnResetRecHk_  = mk(L"BUTTON", L"恢复默认", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_RESET_REC_HK);

    lblHotkeyHint_  = mk(L"STATIC", L"点击输入框直接按组合键录制（录屏过程中再按一次录屏快捷键即可停止）", 0, 0, 0);

    lblSecSave_     = mk(L"STATIC", L"保存、录屏与剪贴板", 0, 0, 0);
    lblSaveDir_     = mk(L"STATIC", L"保存目录：", SS_CENTERIMAGE, 0, 0);
    editSaveDir_    = mk(L"EDIT",   L"", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, IDC_EDIT_SAVEDIR);
    btnBrowseDir_   = mk(L"BUTTON", L"浏览...", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_BROWSE_DIR);
    btnRelDir_      = mk(L"BUTTON", L"相对路径", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_REL_DIR);
    btnOpenDir_     = mk(L"BUTTON", L"打开", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_OPEN_DIR);
    lblResolvedPath_= mk(L"STATIC", L"", SS_PATHELLIPSIS, 0, 0);

    lblFormat_      = mk(L"STATIC", L"截图格式：", SS_CENTERIMAGE, 0, 0);
    comboFormat_    = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, IDC_COMBO_FORMAT);
    SendMessageW(comboFormat_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"PNG（无损原生 24 位，默认）"));
    SendMessageW(comboFormat_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"JPG（高画质 95%，体积更小）"));

    lblRecFps_      = mk(L"STATIC", L"无声录屏：", SS_CENTERIMAGE, 0, 0);
    comboRecFps_    = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 0, IDC_COMBO_REC_FPS);
    SendMessageW(comboRecFps_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MP4 · 30 FPS（推荐，体积小）"));
    SendMessageW(comboRecFps_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MP4 · 60 FPS（高流畅度）"));
    chkRecCursor_   = mk(L"BUTTON", L"录屏包含鼠标指针", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_REC_CURSOR);

    chkSaveFile_    = mk(L"BUTTON", L"截图自动保存到本地文件夹", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_SAVE_FILE);
    chkCopyClip_    = mk(L"BUTTON", L"完成后自动复制到剪贴板（截图贴图 / 录屏贴 MP4 文件）", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_COPY_CLIP);

    lblSecSys_      = mk(L"STATIC", L"系统与显示", 0, 0, 0);
    chkAutostart_   = mk(L"BUTTON", L"开机自动启动（后台极轻量静默挂载托盘）", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_AUTOSTART);
    chkDeepUia_     = mk(L"BUTTON", L"截图启用深度组件识别（支持浏览器 / Electron / WinUI 内部面板）", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_DEEP_UIA);
    chkHdr_         = mk(L"BUTTON", L"截图启用 HDR 屏幕色彩校正（开启 Windows HDR 时避免发白过曝）", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_HDR);
    chkNotify_      = mk(L"BUTTON", L"截图或录屏完成后在右下角显示托盘提示", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_CHK_NOTIFY);

    btnCaptureNow_  = mk(L"BUTTON", L"立即截图", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_CAPTURE_NOW);
    btnRecordNow_   = mk(L"BUTTON", L"开始录屏", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_RECORD_NOW);
    btnSaveCfg_     = mk(L"BUTTON", L"保存并应用", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_SAVE_CFG);
    btnHideTray_    = mk(L"BUTTON", L"隐藏到托盘", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_BTN_HIDE_TRAY);

    lblStatus_      = mk(L"STATIC", L"就绪。程序已在系统托盘后台挂载。", 0, 0, IDC_STATIC_STATUS);
    lblFooterHint_  = mk(L"STATIC", L"提示：关闭此窗口不会退出程序，如需完全退出请右键右下角托盘图标。", 0, 0, 0);

    SetWindowSubclass(editHotkey_, HotkeyEditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(editRecHotkey_, HotkeyEditSubclassProc, 2, reinterpret_cast<DWORD_PTR>(this));
}

void SettingsWindow::LayoutControls(UINT dpi) {
    dpi_ = dpi;
    if (fontBody_) DeleteObject(fontBody_);
    if (fontBold_) DeleteObject(fontBold_);
    if (fontHint_) DeleteObject(fontHint_);

    fontBody_ = CreateUiFont(dpi, 9, FW_NORMAL);
    fontBold_ = CreateUiFont(dpi, 10, FW_SEMIBOLD);
    fontHint_ = CreateUiFont(dpi, 8, FW_NORMAL);

    auto S = [&](int dp) { return ScalePx(dp, dpi); };
    auto setFont = [&](HWND h, HFONT f) {
        if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
    };

    const int margin = S(20);
    const int contentW = S(kClientW_Dp) - margin * 2;
    const int rowH = S(26);
    const int chkH = S(22);
    const int lblW = S(84);
    const int gap = S(8);

    int y = S(16);

    // Section 1: Hotkeys
    MoveWindow(lblSecHotkey_, margin, y, contentW, S(20), TRUE);
    setFont(lblSecHotkey_, fontBold_);
    y += S(26);

    int resetW = S(92);
    int hkEditW = contentW - lblW - resetW - gap;

    MoveWindow(lblHotkey_, margin, y, lblW, rowH, TRUE);
    setFont(lblHotkey_, fontBody_);
    MoveWindow(editHotkey_, margin + lblW, y, hkEditW, rowH, TRUE);
    setFont(editHotkey_, fontBold_);
    MoveWindow(btnResetHotkey_, margin + lblW + hkEditW + gap, y, resetW, rowH, TRUE);
    setFont(btnResetHotkey_, fontBody_);
    y += rowH + S(7);

    MoveWindow(lblRecHotkey_, margin, y, lblW, rowH, TRUE);
    setFont(lblRecHotkey_, fontBody_);
    MoveWindow(editRecHotkey_, margin + lblW, y, hkEditW, rowH, TRUE);
    setFont(editRecHotkey_, fontBold_);
    MoveWindow(btnResetRecHk_, margin + lblW + hkEditW + gap, y, resetW, rowH, TRUE);
    setFont(btnResetRecHk_, fontBody_);
    y += rowH + S(6);

    MoveWindow(lblHotkeyHint_, margin, y, contentW, S(18), TRUE);
    setFont(lblHotkeyHint_, fontHint_);
    y += S(26);

    // Section 2: Save, Record & Clipboard
    MoveWindow(lblSecSave_, margin, y, contentW, S(20), TRUE);
    setFont(lblSecSave_, fontBold_);
    y += S(26);

    MoveWindow(lblSaveDir_, margin, y, lblW, rowH, TRUE);
    setFont(lblSaveDir_, fontBody_);
    int btnBW = S(64);
    int btnRW = S(72);
    int btnOW = S(54);
    int dirEditW = contentW - lblW - btnBW - btnRW - btnOW - gap * 3;
    int x = margin + lblW;
    MoveWindow(editSaveDir_, x, y, dirEditW, rowH, TRUE);
    setFont(editSaveDir_, fontBody_);
    x += dirEditW + gap;
    MoveWindow(btnBrowseDir_, x, y, btnBW, rowH, TRUE);
    setFont(btnBrowseDir_, fontBody_);
    x += btnBW + gap;
    MoveWindow(btnRelDir_, x, y, btnRW, rowH, TRUE);
    setFont(btnRelDir_, fontBody_);
    x += btnRW + gap;
    MoveWindow(btnOpenDir_, x, y, btnOW, rowH, TRUE);
    setFont(btnOpenDir_, fontBody_);
    y += rowH + S(5);

    MoveWindow(lblResolvedPath_, margin + lblW, y, contentW - lblW, S(18), TRUE);
    setFont(lblResolvedPath_, fontHint_);
    y += S(24);

    int comboW = S(236);
    MoveWindow(lblFormat_, margin, y, lblW, rowH, TRUE);
    setFont(lblFormat_, fontBody_);
    MoveWindow(comboFormat_, margin + lblW, y, comboW, S(120), TRUE);
    setFont(comboFormat_, fontBody_);
    y += rowH + S(8);

    MoveWindow(lblRecFps_, margin, y, lblW, rowH, TRUE);
    setFont(lblRecFps_, fontBody_);
    MoveWindow(comboRecFps_, margin + lblW, y, comboW, S(120), TRUE);
    setFont(comboRecFps_, fontBody_);
    MoveWindow(chkRecCursor_, margin + lblW + comboW + S(14), y + S(2), contentW - lblW - comboW - S(14), chkH, TRUE);
    setFont(chkRecCursor_, fontBody_);
    y += rowH + S(10);

    MoveWindow(chkSaveFile_, margin, y, contentW, chkH, TRUE);
    setFont(chkSaveFile_, fontBody_);
    y += chkH + S(4);

    MoveWindow(chkCopyClip_, margin, y, contentW, chkH, TRUE);
    setFont(chkCopyClip_, fontBody_);
    y += chkH + S(16);

    // Section 3: System & Display
    MoveWindow(lblSecSys_, margin, y, contentW, S(20), TRUE);
    setFont(lblSecSys_, fontBold_);
    y += S(26);

    MoveWindow(chkAutostart_, margin, y, contentW, chkH, TRUE);
    setFont(chkAutostart_, fontBody_);
    y += chkH + S(4);

    MoveWindow(chkDeepUia_, margin, y, contentW, chkH, TRUE);
    setFont(chkDeepUia_, fontBody_);
    y += chkH + S(4);

    MoveWindow(chkHdr_, margin, y, contentW, chkH, TRUE);
    setFont(chkHdr_, fontBody_);
    y += chkH + S(4);

    MoveWindow(chkNotify_, margin, y, contentW, chkH, TRUE);
    setFont(chkNotify_, fontBody_);
    y += chkH + S(18);

    // Bottom Actions
    int actH = S(32);
    int capW = S(96);
    int recW = S(96);
    int saveW = S(112);
    int hideW = S(104);
    MoveWindow(btnCaptureNow_, margin, y, capW, actH, TRUE);
    setFont(btnCaptureNow_, fontBody_);
    MoveWindow(btnRecordNow_, margin + capW + gap, y, recW, actH, TRUE);
    setFont(btnRecordNow_, fontBody_);
    MoveWindow(btnSaveCfg_, margin + contentW - hideW - gap - saveW, y, saveW, actH, TRUE);
    setFont(btnSaveCfg_, fontBold_);
    MoveWindow(btnHideTray_, margin + contentW - hideW, y, hideW, actH, TRUE);
    setFont(btnHideTray_, fontBody_);
    y += actH + S(12);

    MoveWindow(lblStatus_, margin, y, contentW, S(20), TRUE);
    setFont(lblStatus_, fontBody_);
    y += S(22);

    MoveWindow(lblFooterHint_, margin, y, contentW, S(18), TRUE);
    setFont(lblFooterHint_, fontHint_);
}

void SettingsWindow::UpdateResolvedPathHint() {
    std::wstring raw = GetControlText(editSaveDir_);
    std::wstring resolved = ResolvePathFromExe(raw);
    std::wstring text = L"实际保存路径：" + resolved;
    SetWindowTextW(lblResolvedPath_, text.c_str());
}

void SettingsWindow::SetStatusText(const std::wstring& text, bool isError) {
    statusIsError_ = isError;
    if (lblStatus_) {
        SetWindowTextW(lblStatus_, text.c_str());
        InvalidateRect(lblStatus_, nullptr, TRUE);
    }
}

void SettingsWindow::BrowseFolder() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"选择保存目录");

    std::wstring curDir = ResolvePathFromExe(GetControlText(editSaveDir_));
    if (EnsureDirectoryExists(curDir)) {
        ComPtr<IShellItem> initItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(curDir.c_str(), nullptr, IID_PPV_ARGS(&initItem)))) {
            dlg->SetFolder(initItem.Get());
        }
    }

    if (SUCCEEDED(dlg->Show(hwnd_))) {
        ComPtr<IShellItem> item;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR pszPath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                std::wstring chosen = NormalizePath(pszPath);
                CoTaskMemFree(pszPath);

                std::wstring exeDir = NormalizePath(GetExeDir());
                if (chosen.size() > exeDir.size() + 1 &&
                    _wcsnicmp(chosen.c_str(), exeDir.c_str(), exeDir.size()) == 0 &&
                    (chosen[exeDir.size()] == L'\\' || chosen[exeDir.size()] == L'/')) {
                    chosen = chosen.substr(exeDir.size() + 1);
                }

                SetWindowTextW(editSaveDir_, chosen.c_str());
                UpdateResolvedPathHint();
                SetStatusText(L"目录已选择，请点击「保存并应用」。", false);
            }
        }
    }
}

void SettingsWindow::ApplyAndSave() {
    UINT normShotVk = (editHotkeyVk_ == VK_ADD) ? VK_OEM_PLUS : editHotkeyVk_;
    UINT normRecVk  = (editRecHotkeyVk_ == VK_ADD) ? VK_OEM_PLUS : editRecHotkeyVk_;
    if (editHotkeyMods_ == editRecHotkeyMods_ && normShotVk == normRecVk) {
        SetStatusText(L"截图快捷键与录屏快捷键不能相同，请修改其中一项。", true);
        return;
    }

    SettingsPatch patch{};
    patch.hotkeyModifiers       = editHotkeyMods_;
    patch.hotkeyVk              = normShotVk;
    patch.recordHotkeyModifiers = editRecHotkeyMods_;
    patch.recordHotkeyVk        = normRecVk;

    std::wstring dir = GetControlText(editSaveDir_);
    patch.saveDir = dir.empty() ? L"screenshot" : dir;

    LRESULT fmtIdx = SendMessageW(comboFormat_, CB_GETCURSEL, 0, 0);
    patch.imageFormat = (fmtIdx == 1) ? ImageFormat::JPG : ImageFormat::PNG;

    LRESULT fpsIdx = SendMessageW(comboRecFps_, CB_GETCURSEL, 0, 0);
    patch.recordFps = (fpsIdx == 1) ? 60 : 30;
    patch.recordCursor = (SendMessageW(chkRecCursor_, BM_GETCHECK, 0, 0) == BST_CHECKED);

    patch.saveToFile           = (SendMessageW(chkSaveFile_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    patch.copyToClipboard      = (SendMessageW(chkCopyClip_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    patch.autostart            = (SendMessageW(chkAutostart_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    patch.deepComponentDetect  = (SendMessageW(chkDeepUia_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    patch.hdrToneMapping       = (SendMessageW(chkHdr_, BM_GETCHECK, 0, 0) == BST_CHECKED);
    patch.showBalloonOnCapture = (SendMessageW(chkNotify_, BM_GETCHECK, 0, 0) == BST_CHECKED);

    std::wstring msg;
    bool ok = true;
    if (callbacks_.onApplySettings) {
        ok = callbacks_.onApplySettings(callbacks_.ctx, patch, msg);
    }
    SetStatusText(msg.empty() ? (ok ? L"设置已保存并生效。" : L"部分设置应用失败。") : msg, !ok);
}

LRESULT SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            CreateControls();
            LayoutControls(GetWindowDpiSafe(hwnd));
            return 0;

        case WM_DPICHANGED: {
            UINT newDpi = HIWORD(wParam);
            auto* suggested = reinterpret_cast<RECT*>(lParam);
            SetWindowPos(hwnd, nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutControls(newDpi);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        }

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (bgBrush_) FillRect(hdc, &rc, bgBrush_);
            return 1;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctl = reinterpret_cast<HWND>(lParam);
            SetBkMode(hdc, TRANSPARENT);
            if (ctl == lblStatus_) {
                SetTextColor(hdc, statusIsError_ ? kErrorTextColor : kAccentTextColor);
            } else if (ctl == lblHotkeyHint_ || ctl == lblResolvedPath_ || ctl == lblFooterHint_) {
                SetTextColor(hdc, kMutedTextColor);
            } else if (ctl == lblSecHotkey_ || ctl == lblSecSave_ || ctl == lblSecSys_) {
                SetTextColor(hdc, RGB(24, 30, 38));
            } else {
                SetTextColor(hdc, RGB(40, 46, 56));
            }
            return reinterpret_cast<LRESULT>(bgBrush_);
        }

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_EDIT_SAVEDIR && code == EN_CHANGE) {
                UpdateResolvedPathHint();
                return 0;
            }
            if (code == BN_CLICKED) {
                switch (id) {
                    case IDC_BTN_RESET_HOTKEY:
                        editHotkeyMods_ = MOD_CONTROL | MOD_ALT;
                        editHotkeyVk_ = VK_OEM_PLUS;
                        SetWindowTextW(editHotkey_, FormatHotkeyDisplay(editHotkeyMods_, editHotkeyVk_).c_str());
                        SetStatusText(L"已恢复默认截图快捷键 Ctrl + Alt + +，请点击「保存并应用」。", false);
                        return 0;
                    case IDC_BTN_RESET_REC_HK:
                        editRecHotkeyMods_ = MOD_CONTROL | MOD_ALT;
                        editRecHotkeyVk_ = 'R';
                        SetWindowTextW(editRecHotkey_, FormatHotkeyDisplay(editRecHotkeyMods_, editRecHotkeyVk_).c_str());
                        SetStatusText(L"已恢复默认录屏快捷键 Ctrl + Alt + R，请点击「保存并应用」。", false);
                        return 0;
                    case IDC_BTN_BROWSE_DIR:
                        BrowseFolder();
                        return 0;
                    case IDC_BTN_REL_DIR:
                        SetWindowTextW(editSaveDir_, L"screenshot");
                        UpdateResolvedPathHint();
                        SetStatusText(L"已恢复默认相对路径 screenshot，请点击「保存并应用」。", false);
                        return 0;
                    case IDC_BTN_OPEN_DIR:
                        if (callbacks_.onOpenSaveFolder) callbacks_.onOpenSaveFolder(callbacks_.ctx);
                        return 0;
                    case IDC_BTN_SAVE_CFG:
                        ApplyAndSave();
                        return 0;
                    case IDC_BTN_CAPTURE_NOW:
                        if (callbacks_.onRequestCapture) callbacks_.onRequestCapture(callbacks_.ctx);
                        return 0;
                    case IDC_BTN_RECORD_NOW:
                        if (callbacks_.onRequestRecord) callbacks_.onRequestRecord(callbacks_.ctx);
                        return 0;
                    case IDC_BTN_HIDE_TRAY:
                        Close();
                        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
                        return 0;
                    default:
                        break;
                }
            }
            break;
        }

        case WM_CLOSE:
            Close();
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            return 0;

        case WM_DESTROY:
            hwnd_ = nullptr;
            ClearControlHandles();
            ReleaseGdiResources();
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace dc
