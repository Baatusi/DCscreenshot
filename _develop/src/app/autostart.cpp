#include "autostart.h"
#include "../common/path_util.h"
#include <windows.h>
#include <vector>

namespace dc {

namespace {
constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kValueName = L"DCscreenshot";

std::wstring ExtractExeFromCommandLine(const std::wstring& cmd) {
    size_t i = 0;
    while (i < cmd.size() && (cmd[i] == L' ' || cmd[i] == L'\t')) ++i;
    if (i >= cmd.size()) return L"";
    if (cmd[i] == L'"') {
        size_t endQuote = cmd.find(L'"', i + 1);
        if (endQuote != std::wstring::npos) {
            return cmd.substr(i + 1, endQuote - i - 1);
        }
        return cmd.substr(i + 1);
    }
    size_t space = cmd.find_first_of(L" \t", i);
    return (space == std::wstring::npos) ? cmd.substr(i) : cmd.substr(i, space - i);
}
} // namespace

bool IsAutostartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD cbData = 0;
    LONG res = RegQueryValueExW(hKey, kValueName, nullptr, &type, nullptr, &cbData);
    if (res != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || cbData <= sizeof(wchar_t)) {
        RegCloseKey(hKey);
        return false;
    }
    std::vector<wchar_t> buf(cbData / sizeof(wchar_t) + 1, L'\0');
    res = RegQueryValueExW(hKey, kValueName, nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &cbData);
    RegCloseKey(hKey);
    if (res != ERROR_SUCCESS) return false;

    std::wstring regExe = NormalizePath(ExtractExeFromCommandLine(buf.data()));
    std::wstring curExe = NormalizePath(GetExePath());
    return !regExe.empty() && _wcsicmp(regExe.c_str(), curExe.c_str()) == 0;
}

bool SetAutostartEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG res = ERROR_SUCCESS;
    if (enable) {
        std::wstring cmd = L"\"" + GetExePath() + L"\" --autostart";
        DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        res = RegSetValueExW(hKey, kValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
    } else {
        res = RegDeleteValueW(hKey, kValueName);
        if (res == ERROR_FILE_NOT_FOUND) res = ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS;
}

} // namespace dc
