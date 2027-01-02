#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <compressapi.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <cwchar>

#include "../common/dpi.h"
#include "../common/path_util.h"
#include "installer_res.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr const wchar_t* kInstallerWndClass = L"DCscreenshot_Installer_Wnd";
constexpr const wchar_t* kAppHostWndClass   = L"DCscreenshot_MainHost_Wnd";
constexpr UINT kAppQuitMsg                  = WM_APP + 4;
constexpr const wchar_t* kUninstallRegKey   = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DCscreenshot";
constexpr const wchar_t* kRunRegKey         = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kAppName           = L"DCscreenshot";
constexpr const wchar_t* kAppVersion        = L"1.2.1";

constexpr COLORREF kBgColor     = RGB(248, 249, 251);
constexpr COLORREF kHeaderBg    = RGB(255, 255, 255);
constexpr COLORREF kMutedColor  = RGB(106, 115, 128);
constexpr COLORREF kAccentColor = RGB(7, 160, 80);
constexpr COLORREF kErrorColor  = RGB(214, 48, 49);

constexpr int kWinW_Dp = 520;
constexpr int kWinH_Dp = 368;

std::wstring GetText(HWND h) {
    int len = GetWindowTextLengthW(h);
    if (len <= 0) return L"";
    std::wstring s(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    s.resize(static_cast<size_t>(len));
    return s;
}

std::wstring GetDefaultInstallDir() {
    PWSTR localApp = nullptr;
    std::wstring dir = L"C:\\DCscreenshot";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localApp)) && localApp) {
        dir = dc::JoinPath(localApp, kAppName);
        CoTaskMemFree(localApp);
    }
    return dir;
}

std::wstring GetKnownFolder(REFKNOWNFOLDERID fid) {
    PWSTR p = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(fid, 0, nullptr, &p)) && p) {
        res = p;
        CoTaskMemFree(p);
    }
    return res;
}

std::wstring GetFileNameComponent(const std::wstring& path) {
    std::wstring p = path;
    while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? p : p.substr(slash + 1);
}

bool HasTrailingFolderName(const std::wstring& dir, const wchar_t* expectedLeaf) {
    std::wstring leaf = GetFileNameComponent(dir);
    return !leaf.empty() && _wcsicmp(leaf.c_str(), expectedLeaf) == 0;
}

// B4: Wait for the actual OS process to terminate (not merely window destruction) so the
// exe image lock is completely released before overwriting or deleting DCscreenshot.exe!
void StopRunningApp() {
    for (int round = 0; round < 3; ++round) {
        HWND h = FindWindowW(kAppHostWndClass, nullptr);
        if (!h) break;

        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        HANDLE hProc = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;

        PostMessageW(h, kAppQuitMsg, 0, 0);

        if (hProc) {
            WaitForSingleObject(hProc, 5000);
            CloseHandle(hProc);
        } else {
            for (int i = 0; i < 30 && FindWindowW(kAppHostWndClass, nullptr); ++i) {
                Sleep(100);
            }
            Sleep(250);
        }
    }
}

bool CreateShortcut(const std::wstring& lnkPath,
                    const std::wstring& targetPath,
                    const std::wstring& args,
                    const std::wstring& workDir,
                    const std::wstring& desc,
                    const std::wstring& iconPath) {
    size_t slash = lnkPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        dc::EnsureDirectoryExists(lnkPath.substr(0, slash));
    }

    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return false;
    }
    link->SetPath(targetPath.c_str());
    if (!args.empty()) link->SetArguments(args.c_str());
    if (!workDir.empty()) link->SetWorkingDirectory(workDir.c_str());
    if (!desc.empty()) link->SetDescription(desc.c_str());
    if (!iconPath.empty()) link->SetIconLocation(iconPath.c_str(), 0);

    ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf)) || !pf) return false;
    return SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
}

// S2: Decompress LZMS-packed DCscreenshot.exe embedded in RCDATA using built-in cabinet.dll
bool WriteEmbeddedAppExe(HINSTANCE hInst, const std::wstring& outPath, DWORD& outSizeBytes) {
    outSizeBytes = 0;
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(IDR_APP_PAYLOAD), RT_RCDATA);
    if (!hRes) return false;
    DWORD compSize = SizeofResource(hInst, hRes);
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem || compSize == 0) return false;
    const void* compData = LockResource(hMem);
    if (!compData) return false;

    DECOMPRESSOR_HANDLE hDecomp = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &hDecomp)) {
        return false;
    }

    SIZE_T rawBufSize = 0;
    Decompress(hDecomp, compData, compSize, nullptr, 0, &rawBufSize);
    if (rawBufSize == 0) {
        CloseDecompressor(hDecomp);
        return false;
    }

    std::vector<BYTE> raw(rawBufSize);
    SIZE_T actualSize = 0;
    BOOL decompOk = Decompress(hDecomp, compData, compSize, raw.data(), raw.size(), &actualSize);
    CloseDecompressor(hDecomp);
    if (!decompOk || actualSize == 0) {
        return false;
    }

    HANDLE hFile = CreateFileW(outPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(hFile, raw.data(), static_cast<DWORD>(actualSize), &written, nullptr);
    CloseHandle(hFile);
    if (!ok || written != static_cast<DWORD>(actualSize)) return false;

    outSizeBytes = static_cast<DWORD>(actualSize);
    return true;
}

// S2: Strip the embedded app payload from the copied Uninstall.exe so Uninstall.exe stays minimal
void StripPayloadFromUninstaller(const std::wstring& uninstallExePath) {
    std::vector<WORD> langs;
    HMODULE hMod = LoadLibraryExW(uninstallExePath.c_str(), nullptr,
                                  LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (hMod) {
        EnumResourceLanguagesW(
            hMod, RT_RCDATA, MAKEINTRESOURCEW(IDR_APP_PAYLOAD),
            [](HMODULE, LPCWSTR, LPCWSTR, WORD wLang, LONG_PTR lParam) -> BOOL {
                reinterpret_cast<std::vector<WORD>*>(lParam)->push_back(wLang);
                return TRUE;
            },
            reinterpret_cast<LONG_PTR>(&langs));
        FreeLibrary(hMod);
    }
    if (langs.empty()) {
        langs.push_back(MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL));
    }

    HANDLE hUpd = BeginUpdateResourceW(uninstallExePath.c_str(), FALSE);
    if (!hUpd) return;
    bool updated = false;
    for (WORD lang : langs) {
        if (UpdateResourceW(hUpd, RT_RCDATA, MAKEINTRESOURCEW(IDR_APP_PAYLOAD), lang, nullptr, 0)) {
            updated = true;
        }
    }
    EndUpdateResourceW(hUpd, !updated);
}

bool WriteRegSz(HKEY hKey, const wchar_t* name, const std::wstring& val) {
    DWORD bytes = static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t));
    return RegSetValueExW(hKey, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()), bytes) == ERROR_SUCCESS;
}

bool WriteRegDword(HKEY hKey, const wchar_t* name, DWORD val) {
    return RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val)) == ERROR_SUCCESS;
}

std::wstring ReadRegSz(HKEY root, const wchar_t* subKey, const wchar_t* name) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return L"";
    DWORD type = 0, cb = 0;
    std::wstring res;
    if (RegQueryValueExW(hKey, name, nullptr, &type, nullptr, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && cb > 0) {
        std::vector<wchar_t> buf(cb / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(hKey, name, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &cb) == ERROR_SUCCESS) {
            res = buf.data();
        }
    }
    RegCloseKey(hKey);
    return res;
}

bool DirectoryHasFiles(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(dc::JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

void DeleteDirectoryRecursive(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(dc::JoinPath(dir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring full = dc::JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirectoryRecursive(full);
            } else {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(full.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

void ScheduleSelfDelete(const std::wstring& selfExePath, const std::wstring& installDir) {
    std::wstring cmd = L"/c ping 127.0.0.1 -n 2 >nul & del /f /q \"" + selfExePath +
                       L"\" >nul 2>&1 & rd \"" + installDir + L"\" >nul 2>&1";
    ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
}

int RunUninstaller(bool quiet) {
    // B3: Require a valid registry installation record — NEVER fall back to GetExeDir()
    // so running DCscreenshotSetup.exe --uninstall in Downloads cannot delete arbitrary files!
    std::wstring installDir = ReadRegSz(HKEY_CURRENT_USER, kUninstallRegKey, L"InstallLocation");
    if (installDir.empty()) {
        if (!quiet) {
            MessageBoxW(
                nullptr,
                L"未检测到已安装的 DCscreenshot 注册记录，已中止卸载以避免误删当前目录文件。",
                L"无法卸载 DCscreenshot",
                MB_OK | MB_ICONWARNING);
        }
        return 1;
    }
    installDir = dc::NormalizePath(installDir);

    std::wstring selfPath = dc::NormalizePath(dc::GetExePath());
    std::wstring selfDir  = dc::NormalizePath(dc::GetExeDir());
    std::wstring selfName = GetFileNameComponent(selfPath);
    bool isInstalledUninstaller = (_wcsicmp(selfName.c_str(), L"Uninstall.exe") == 0) &&
                                  (_wcsicmp(selfDir.c_str(), installDir.c_str()) == 0);

    if (!quiet) {
        std::wstring prompt = L"确定要从您的电脑中卸载 DCscreenshot 吗？\n\n安装位置：" + installDir;
        if (MessageBoxW(nullptr, prompt.c_str(), L"卸载 DCscreenshot", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return 0;
        }
    }

    bool deleteScreenshots = false;
    std::wstring shotDir = dc::JoinPath(installDir, L"screenshot");
    if (!quiet && DirectoryHasFiles(shotDir)) {
        int ans = MessageBoxW(
            nullptr,
            L"检测到安装目录中存在已保存的截图文件（screenshot 文件夹）。\n\n是否同时删除这些截图文件？\n\n选择「否」将为您保留截图文件。",
            L"保留截图文件？",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        deleteScreenshots = (ans == IDYES);
    }

    // 1. Gracefully exit running DCscreenshot instance and wait for full process termination (B4)
    StopRunningApp();

    // 2. Remove autostart registry entry
    HKEY hRun = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegKey, 0, KEY_WRITE, &hRun) == ERROR_SUCCESS) {
        RegDeleteValueW(hRun, kAppName);
        RegCloseKey(hRun);
    }

    // 3. Remove shortcuts
    std::wstring desktopLnk = ReadRegSz(HKEY_CURRENT_USER, kUninstallRegKey, L"DesktopShortcut");
    if (desktopLnk.empty()) {
        std::wstring desk = GetKnownFolder(FOLDERID_Desktop);
        if (!desk.empty()) desktopLnk = dc::JoinPath(desk, L"DCscreenshot.lnk");
    }
    if (!desktopLnk.empty()) DeleteFileW(desktopLnk.c_str());

    std::wstring startDir = ReadRegSz(HKEY_CURRENT_USER, kUninstallRegKey, L"StartMenuDir");
    if (startDir.empty()) {
        std::wstring progs = GetKnownFolder(FOLDERID_Programs);
        if (!progs.empty()) startDir = dc::JoinPath(progs, kAppName);
    }
    if (!startDir.empty()) DeleteDirectoryRecursive(startDir);

    // 4. Delete app files inside the verified installDir
    DeleteFileW(dc::JoinPath(installDir, L"DCscreenshot.exe").c_str());
    DeleteFileW(dc::JoinPath(installDir, L"config.ini").c_str());
    if (deleteScreenshots) {
        DeleteDirectoryRecursive(shotDir);
    } else {
        RemoveDirectoryW(shotDir.c_str());
    }

    // 5. Remove Windows Apps & Features uninstall registry key
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallRegKey);

    // 6. Only self-delete if running as <installDir>\Uninstall.exe; otherwise delete installed Uninstall.exe directly
    std::wstring installedUninst = dc::JoinPath(installDir, L"Uninstall.exe");
    if (isInstalledUninstaller) {
        ScheduleSelfDelete(selfPath, installDir);
    } else {
        DeleteFileW(installedUninst.c_str());
        RemoveDirectoryW(installDir.c_str());
    }

    if (!quiet) {
        std::wstring doneMsg = deleteScreenshots
            ? L"DCscreenshot 已彻底卸载完成。"
            : L"DCscreenshot 已卸载完成（如存在截图文件已为您保留）。";
        MessageBoxW(nullptr, doneMsg.c_str(), L"卸载完成", MB_OK | MB_ICONINFORMATION);
    }
    return 0;
}

class InstallerWindow {
public:
    explicit InstallerWindow(HINSTANCE hInst) : hInst_(hInst) {}

    ~InstallerWindow() {
        if (fontTitle_) DeleteObject(fontTitle_);
        if (fontBody_)  DeleteObject(fontBody_);
        if (fontBold_)  DeleteObject(fontBold_);
        if (fontHint_)  DeleteObject(fontHint_);
        if (bgBrush_)   DeleteObject(bgBrush_);
        if (hdrBrush_)  DeleteObject(hdrBrush_);
        if (hBigIcon_)  DestroyIcon(hBigIcon_);
    }

    int Run() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hIcon = static_cast<HICON>(LoadImageW(hInst_, MAKEINTRESOURCEW(IDI_INSTALLER_ICON), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        wc.hIconSm = static_cast<HICON>(LoadImageW(hInst_, MAKEINTRESOURCEW(IDI_INSTALLER_ICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kInstallerWndClass;
        RegisterClassExW(&wc);

        bgBrush_  = CreateSolidBrush(kBgColor);
        hdrBrush_ = CreateSolidBrush(kHeaderBg);

        POINT pt{};
        GetCursorPos(&pt);
        UINT initDpi = dc::GetMonitorDpiAtPoint(pt);

        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        RECT rc{ 0, 0, dc::ScalePx(kWinW_Dp, initDpi), dc::ScalePx(kWinH_Dp, initDpi) };
        AdjustWindowRectExForDpi(&rc, style, FALSE, 0, initDpi);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;

        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
        if (mon && GetMonitorInfoW(mon, &mi)) {
            x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
            y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
        }

        hwnd_ = CreateWindowExW(
            0, kInstallerWndClass, L"DCscreenshot 安装向导", style,
            x, y, w, h, nullptr, nullptr, hInst_, this);

        if (!hwnd_) return 1;
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(hwnd_, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return static_cast<int>(msg.wParam);
    }

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        InstallerWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<InstallerWindow*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<InstallerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) return self->WndProc(hwnd, msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void CreateControls() {
        auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style, DWORD ex, int id) -> HWND {
            return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style,
                                   0, 0, 10, 10, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst_, nullptr);
        };

        lblTitle_    = mk(L"STATIC", L"安装 DCscreenshot", 0, 0, 0);
        lblSubtitle_ = mk(L"STATIC", L"极简零依赖原生截图工具 · 托盘轻挂载 · 支持高分屏与自定义快捷键", 0, 0, 0);

        lblDir_      = mk(L"STATIC", L"选择安装目录：", 0, 0, 0);
        editDir_     = mk(L"EDIT", GetDefaultInstallDir().c_str(), ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, IDC_INST_EDIT_DIR);
        btnBrowse_   = mk(L"BUTTON", L"浏览...", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_INST_BTN_BROWSE);
        lblDirHint_  = mk(L"STATIC", L"提示：默认截图保存在安装目录下的 screenshot 子文件夹，安装后可在应用内自定义。", 0, 0, 0);

        chkDesktop_  = mk(L"BUTTON", L"创建桌面快捷方式", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_INST_CHK_DESKTOP);
        chkStart_    = mk(L"BUTTON", L"创建开始菜单快捷方式", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_INST_CHK_START);
        chkLaunch_   = mk(L"BUTTON", L"安装完成后立即打开 DCscreenshot（可配置开机自启与快捷键）", BS_AUTOCHECKBOX | WS_TABSTOP, 0, IDC_INST_CHK_LAUNCH);

        SendMessageW(chkDesktop_, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(chkStart_, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(chkLaunch_, BM_SETCHECK, BST_CHECKED, 0);

        lblStatus_   = mk(L"STATIC", L"已就绪。安装后可在 Windows「应用与功能」中随时干净卸载。", 0, 0, IDC_INST_STATUS);
        btnInstall_  = mk(L"BUTTON", L"立即安装", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, IDC_INST_BTN_INSTALL);
        btnCancel_   = mk(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 0, IDC_INST_BTN_CANCEL);
    }

    void Layout(UINT dpi) {
        dpi_ = dpi;
        if (fontTitle_) DeleteObject(fontTitle_);
        if (fontBody_)  DeleteObject(fontBody_);
        if (fontBold_)  DeleteObject(fontBold_);
        if (fontHint_)  DeleteObject(fontHint_);
        if (hBigIcon_)  DestroyIcon(hBigIcon_);

        fontTitle_ = dc::CreateUiFont(dpi, 13, FW_BOLD);
        fontBody_  = dc::CreateUiFont(dpi, 9, FW_NORMAL);
        fontBold_  = dc::CreateUiFont(dpi, 9, FW_SEMIBOLD);
        fontHint_  = dc::CreateUiFont(dpi, 8, FW_NORMAL);

        int iconSz = dc::ScalePx(44, dpi);
        hBigIcon_ = static_cast<HICON>(LoadImageW(
            hInst_, MAKEINTRESOURCEW(IDI_INSTALLER_ICON), IMAGE_ICON, iconSz, iconSz, LR_DEFAULTCOLOR));

        auto S = [&](int dp) { return dc::ScalePx(dp, dpi); };
        auto setF = [&](HWND h, HFONT f) {
            if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
        };

        const int margin = S(22);
        const int contentW = S(kWinW_Dp) - margin * 2;
        headerH_ = S(78);

        int tx = margin + iconSz + S(14);
        int tw = contentW - iconSz - S(14);
        MoveWindow(lblTitle_, tx, S(16), tw, S(26), TRUE);
        setF(lblTitle_, fontTitle_);
        MoveWindow(lblSubtitle_, tx, S(45), tw, S(20), TRUE);
        setF(lblSubtitle_, fontHint_);

        int y = headerH_ + S(18);
        MoveWindow(lblDir_, margin, y, contentW, S(20), TRUE);
        setF(lblDir_, fontBold_);
        y += S(24);

        int browseW = S(78);
        int gap = S(8);
        int rowH = S(28);
        MoveWindow(editDir_, margin, y, contentW - browseW - gap, rowH, TRUE);
        setF(editDir_, fontBody_);
        MoveWindow(btnBrowse_, margin + contentW - browseW, y, browseW, rowH, TRUE);
        setF(btnBrowse_, fontBody_);
        y += rowH + S(6);

        MoveWindow(lblDirHint_, margin, y, contentW, S(18), TRUE);
        setF(lblDirHint_, fontHint_);
        y += S(30);

        int chkH = S(24);
        MoveWindow(chkDesktop_, margin, y, contentW, chkH, TRUE);
        setF(chkDesktop_, fontBody_);
        y += chkH + S(4);

        MoveWindow(chkStart_, margin, y, contentW, chkH, TRUE);
        setF(chkStart_, fontBody_);
        y += chkH + S(4);

        MoveWindow(chkLaunch_, margin, y, contentW, chkH, TRUE);
        setF(chkLaunch_, fontBody_);
        y += chkH + S(20);

        MoveWindow(lblStatus_, margin, y, contentW, S(20), TRUE);
        setF(lblStatus_, fontHint_);
        y += S(28);

        int btnW = S(104);
        int btnH = S(32);
        MoveWindow(btnInstall_, margin + contentW - btnW * 2 - gap, y, btnW, btnH, TRUE);
        setF(btnInstall_, fontBold_);
        MoveWindow(btnCancel_, margin + contentW - btnW, y, btnW, btnH, TRUE);
        setF(btnCancel_, fontBody_);
    }

    void SetStatus(const std::wstring& text, bool isErr) {
        statusIsErr_ = isErr;
        SetWindowTextW(lblStatus_, text.c_str());
        InvalidateRect(lblStatus_, nullptr, TRUE);
    }

    void OnBrowse() {
        ComPtr<IFileOpenDialog> dlg;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            return;
        }
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dlg->SetTitle(L"选择 DCscreenshot 安装位置");

        if (SUCCEEDED(dlg->Show(hwnd_))) {
            ComPtr<IShellItem> item;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    std::wstring chosen = dc::NormalizePath(path);
                    CoTaskMemFree(path);
                    if (!HasTrailingFolderName(chosen, kAppName)) {
                        chosen = dc::JoinPath(chosen, kAppName);
                    }
                    SetWindowTextW(editDir_, chosen.c_str());
                    SetStatus(L"安装路径已更新。", false);
                }
            }
        }
    }

    void OnInstall() {
        std::wstring installDir = dc::NormalizePath(GetText(editDir_));
        if (installDir.empty() || !dc::IsAbsolutePath(installDir)) {
            SetStatus(L"请输入有效的绝对安装路径（例如 D:\\DCscreenshot）。", true);
            return;
        }

        if (!dc::IsDirectoryWritable(installDir)) {
            SetStatus(L"该目录无写入权限，请选择用户可写目录（如 D:\\DCscreenshot 或默认路径）。", true);
            MessageBoxW(
                hwnd_,
                L"当前无法写入所选目录（可能是系统受保护目录如 C:\\Program Files）。\n\n建议选择用户可写目录（如默认路径或 D:\\DCscreenshot），这样不仅无需管理员权限，截图也能直接保存在安装目录下的 screenshot 文件夹中。",
                L"目录无写入权限",
                MB_OK | MB_ICONWARNING);
            return;
        }

        EnableWindow(btnInstall_, FALSE);
        SetStatus(L"正在安装 DCscreenshot...", false);

        // Close existing instance and wait for full kernel process termination (B4)
        StopRunningApp();

        std::wstring shotDir = dc::JoinPath(installDir, L"screenshot");
        dc::EnsureDirectoryExists(shotDir);

        std::wstring appExePath = dc::JoinPath(installDir, L"DCscreenshot.exe");
        DWORD appSize = 0;
        if (!WriteEmbeddedAppExe(hInst_, appExePath, appSize)) {
            EnableWindow(btnInstall_, TRUE);
            SetStatus(L"写入主程序失败，请检查目标目录是否被占用或无写权限。", true);
            return;
        }

        // Copy installer as Uninstall.exe and strip the embedded payload (S2)
        std::wstring uninstallExePath = dc::JoinPath(installDir, L"Uninstall.exe");
        std::wstring selfPath = dc::GetExePath();
        if (_wcsicmp(selfPath.c_str(), uninstallExePath.c_str()) != 0) {
            if (CopyFileW(selfPath.c_str(), uninstallExePath.c_str(), FALSE)) {
                StripPayloadFromUninstaller(uninstallExePath);
            }
        }

        bool makeDesktop = (SendMessageW(chkDesktop_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        bool makeStart   = (SendMessageW(chkStart_, BM_GETCHECK, 0, 0) == BST_CHECKED);
        bool launchNow   = (SendMessageW(chkLaunch_, BM_GETCHECK, 0, 0) == BST_CHECKED);

        std::wstring desktopLnkPath;
        if (makeDesktop) {
            std::wstring desk = GetKnownFolder(FOLDERID_Desktop);
            if (!desk.empty()) {
                desktopLnkPath = dc::JoinPath(desk, L"DCscreenshot.lnk");
                CreateShortcut(desktopLnkPath, appExePath, L"", installDir,
                               L"DCscreenshot 极简截图工具", appExePath);
            }
        }

        std::wstring startMenuDir;
        if (makeStart) {
            std::wstring progs = GetKnownFolder(FOLDERID_Programs);
            if (!progs.empty()) {
                startMenuDir = dc::JoinPath(progs, kAppName);
                CreateShortcut(dc::JoinPath(startMenuDir, L"DCscreenshot.lnk"),
                               appExePath, L"", installDir,
                               L"DCscreenshot 极简截图工具", appExePath);
                CreateShortcut(dc::JoinPath(startMenuDir, L"卸载 DCscreenshot.lnk"),
                               uninstallExePath, L"--uninstall", installDir,
                               L"卸载 DCscreenshot", appExePath);
            }
        }

        HKEY hUninst = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallRegKey, 0, nullptr, 0,
                            KEY_WRITE, nullptr, &hUninst, nullptr) == ERROR_SUCCESS) {
            WriteRegSz(hUninst, L"DisplayName", kAppName);
            WriteRegSz(hUninst, L"DisplayVersion", kAppVersion);
            WriteRegSz(hUninst, L"Publisher", kAppName);
            WriteRegSz(hUninst, L"InstallLocation", installDir);
            WriteRegSz(hUninst, L"DisplayIcon", appExePath + L",0");
            WriteRegSz(hUninst, L"UninstallString", L"\"" + uninstallExePath + L"\" --uninstall");
            WriteRegSz(hUninst, L"QuietUninstallString", L"\"" + uninstallExePath + L"\" --uninstall --quiet");
            if (!desktopLnkPath.empty()) WriteRegSz(hUninst, L"DesktopShortcut", desktopLnkPath);
            if (!startMenuDir.empty())   WriteRegSz(hUninst, L"StartMenuDir", startMenuDir);
            WriteRegDword(hUninst, L"EstimatedSize", (appSize / 1024) + 256);
            WriteRegDword(hUninst, L"NoModify", 1);
            WriteRegDword(hUninst, L"NoRepair", 1);
            RegCloseKey(hUninst);
        }

        SetStatus(L"安装成功！", false);

        if (launchNow) {
            ShellExecuteW(nullptr, L"open", appExePath.c_str(), nullptr, installDir.c_str(), SW_SHOWNORMAL);
        } else {
            MessageBoxW(hwnd_,
                        (L"DCscreenshot 已成功安装到：\n" + installDir +
                         L"\n\n您可随时通过快捷方式打开应用并配置开机自启或快捷键。").c_str(),
                        L"安装完成", MB_OK | MB_ICONINFORMATION);
        }

        DestroyWindow(hwnd_);
    }

    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_CREATE:
                CreateControls();
                Layout(dc::GetWindowDpiSafe(hwnd));
                return 0;

            case WM_DPICHANGED: {
                UINT newDpi = HIWORD(wParam);
                auto* rc = reinterpret_cast<RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                Layout(newDpi);
                InvalidateRect(hwnd, nullptr, TRUE);
                return 0;
            }

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd, &ps);
                RECT rc{};
                GetClientRect(hwnd, &rc);

                RECT hdrRc{ 0, 0, rc.right, headerH_ };
                FillRect(hdc, &hdrRc, hdrBrush_);
                RECT bodyRc{ 0, headerH_, rc.right, rc.bottom };
                FillRect(hdc, &bodyRc, bgBrush_);

                HPEN sepPen = CreatePen(PS_SOLID, 1, RGB(225, 229, 235));
                HGDIOBJ oldPen = SelectObject(hdc, sepPen);
                MoveToEx(hdc, 0, headerH_ - 1, nullptr);
                LineTo(hdc, rc.right, headerH_ - 1);
                SelectObject(hdc, oldPen);
                DeleteObject(sepPen);

                if (hBigIcon_) {
                    int iconSz = dc::ScalePx(44, dpi_);
                    DrawIconEx(hdc, dc::ScalePx(22, dpi_), (headerH_ - iconSz) / 2,
                               hBigIcon_, iconSz, iconSz, 0, nullptr, DI_NORMAL);
                }

                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                HWND ctl = reinterpret_cast<HWND>(lParam);
                SetBkMode(hdc, TRANSPARENT);
                if (ctl == lblTitle_) {
                    SetTextColor(hdc, RGB(20, 26, 34));
                    return reinterpret_cast<LRESULT>(hdrBrush_);
                }
                if (ctl == lblSubtitle_) {
                    SetTextColor(hdc, kMutedColor);
                    return reinterpret_cast<LRESULT>(hdrBrush_);
                }
                if (ctl == lblStatus_) {
                    SetTextColor(hdc, statusIsErr_ ? kErrorColor : kAccentColor);
                    return reinterpret_cast<LRESULT>(bgBrush_);
                }
                if (ctl == lblDirHint_) {
                    SetTextColor(hdc, kMutedColor);
                    return reinterpret_cast<LRESULT>(bgBrush_);
                }
                SetTextColor(hdc, RGB(34, 40, 48));
                return reinterpret_cast<LRESULT>(bgBrush_);
            }

            case WM_COMMAND:
                if (HIWORD(wParam) == BN_CLICKED) {
                    switch (LOWORD(wParam)) {
                        case IDC_INST_BTN_BROWSE:  OnBrowse(); return 0;
                        case IDC_INST_BTN_INSTALL: OnInstall(); return 0;
                        case IDC_INST_BTN_CANCEL:  DestroyWindow(hwnd); return 0;
                        default: break;
                    }
                }
                break;

            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    int headerH_ = 78;
    bool statusIsErr_ = false;

    HFONT fontTitle_ = nullptr;
    HFONT fontBody_  = nullptr;
    HFONT fontBold_  = nullptr;
    HFONT fontHint_  = nullptr;
    HBRUSH bgBrush_  = nullptr;
    HBRUSH hdrBrush_ = nullptr;
    HICON hBigIcon_  = nullptr;

    HWND lblTitle_    = nullptr;
    HWND lblSubtitle_ = nullptr;
    HWND lblDir_      = nullptr;
    HWND editDir_     = nullptr;
    HWND btnBrowse_   = nullptr;
    HWND lblDirHint_  = nullptr;
    HWND chkDesktop_  = nullptr;
    HWND chkStart_    = nullptr;
    HWND chkLaunch_   = nullptr;
    HWND lblStatus_   = nullptr;
    HWND btnInstall_  = nullptr;
    HWND btnCancel_   = nullptr;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    dc::EnablePerMonitorV2Dpi();

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);

    bool isUninstall = (lpCmdLine && wcsstr(lpCmdLine, L"--uninstall") != nullptr);
    bool isQuiet     = (lpCmdLine && wcsstr(lpCmdLine, L"--quiet") != nullptr);

    int rc = 0;
    if (isUninstall) {
        rc = RunUninstaller(isQuiet);
    } else {
        InstallerWindow win(hInstance);
        rc = win.Run();
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
    return rc;
}
