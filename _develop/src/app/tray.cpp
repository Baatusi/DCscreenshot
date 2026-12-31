#include "tray.h"
#include "resource.h"

namespace dc {

TrayIcon::~TrayIcon() {
    Destroy();
}

bool TrayIcon::Init(HWND hwnd, HICON hIcon, const std::wstring& tooltip) {
    hwnd_ = hwnd;
    hIcon_ = hIcon;
    tooltip_ = tooltip;
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = hIcon_;
    wcsncpy_s(nid.szTip, tooltip_.c_str(), _TRUNCATE);

    added_ = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    return added_;
}

void TrayIcon::ReaddIfNeeded() {
    if (!hwnd_ || !hIcon_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = hIcon_;
    wcsncpy_s(nid.szTip, tooltip_.c_str(), _TRUNCATE);
    added_ = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
}

void TrayIcon::Destroy() {
    if (added_ && hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
}

void TrayIcon::UpdateTooltip(const std::wstring& tooltip) {
    tooltip_ = tooltip;
    if (!added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(nid.szTip, tooltip_.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::ShowBalloon(const std::wstring& title, const std::wstring& body, DWORD flags) {
    if (!added_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = flags | NIIF_NOSOUND;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, body.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::ShowContextMenu(const std::wstring& hotkeyText, const std::wstring& recordHotkeyText,
                               bool autostartEnabled, bool isRecording) {
    if (!hwnd_) return;
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    std::wstring capLabel = L"立即截图 (" + hotkeyText + L")";
    std::wstring recLabel = (isRecording ? L"■ 停止录屏 (" : L"● 开始录屏 (") + recordHotkeyText + L")";
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_CAPTURE, capLabel.c_str());
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_RECORD, recLabel.c_str());
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_OPEN_DIR, L"打开保存文件夹");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SETTINGS, L"设置...");
    AppendMenuW(hMenu, MF_STRING | (autostartEnabled ? MF_CHECKED : MF_UNCHECKED),
                IDM_TRAY_AUTOSTART, L"开机自启动");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT, L"退出");

    SetMenuDefaultItem(hMenu, IDM_TRAY_SETTINGS, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenuEx(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

} // namespace dc
