#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace dc {

inline std::wstring GetExePath() {
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return L"";
        if (len < buf.size() - 1) {
            return std::wstring(buf.data(), len);
        }
        buf.resize(buf.size() * 2);
    }
}

inline std::wstring GetExeDir() {
    std::wstring path = GetExePath();
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

inline bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    if (p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/')) return true;
    return false;
}

inline std::wstring JoinPath(const std::wstring& base, const std::wstring& rel) {
    if (base.empty()) return rel;
    if (rel.empty()) return base;
    bool baseSlash = (base.back() == L'\\' || base.back() == L'/');
    bool relSlash = (rel.front() == L'\\' || rel.front() == L'/');
    if (baseSlash && relSlash) return base + rel.substr(1);
    if (!baseSlash && !relSlash) return base + L"\\" + rel;
    return base + rel;
}

inline std::wstring NormalizePath(const std::wstring& path) {
    if (path.empty()) return L"";
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return path;
    std::vector<wchar_t> buf(needed + 1);
    DWORD len = GetFullPathNameW(path.c_str(), needed + 1, buf.data(), nullptr);
    if (len == 0) return path;
    std::wstring res(buf.data(), len);
    while (res.size() > 3 && (res.back() == L'\\' || res.back() == L'/')) {
        res.pop_back();
    }
    return res;
}

inline std::wstring ResolvePathFromExe(const std::wstring& pathOrRel) {
    if (pathOrRel.empty()) {
        return JoinPath(GetExeDir(), L"screenshot");
    }
    if (IsAbsolutePath(pathOrRel)) {
        return NormalizePath(pathOrRel);
    }
    return NormalizePath(JoinPath(GetExeDir(), pathOrRel));
}

inline bool EnsureDirectoryExists(const std::wstring& dir) {
    if (dir.empty()) return false;
    int res = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || res == ERROR_FILE_EXISTS;
}

inline bool IsDirectoryWritable(const std::wstring& dir) {
    if (!EnsureDirectoryExists(dir)) return false;
    std::wstring probe = JoinPath(dir, L".dc_write_test.tmp");
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

inline std::wstring GetFallbackPicturesDir() {
    PWSTR pics = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pics)) && pics) {
        dir = JoinPath(pics, L"DCscreenshot");
        CoTaskMemFree(pics);
    } else {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        dir = JoinPath(tmp, L"DCscreenshot");
    }
    EnsureDirectoryExists(dir);
    return dir;
}

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

} // namespace dc
