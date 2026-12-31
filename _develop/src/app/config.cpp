#include "config.h"
#include "../common/path_util.h"
#include "autostart.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace dc {

namespace {

std::string TrimAscii(const char* begin, const char* end) {
    while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r' || *begin == '\n')) ++begin;
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) --end;
    return std::string(begin, static_cast<size_t>(end - begin));
}

bool ParseBool(const std::string& v, bool fallback) {
    if (v == "1" || v == "true" || v == "TRUE" || v == "yes") return true;
    if (v == "0" || v == "false" || v == "FALSE" || v == "no") return false;
    return fallback;
}

int ParseInt(const std::string& v, int fallback) {
    if (v.empty()) return fallback;
    char* endPtr = nullptr;
    long val = std::strtol(v.c_str(), &endPtr, 10);
    return (endPtr && endPtr != v.c_str()) ? static_cast<int>(val) : fallback;
}

UINT ParseUInt(const std::string& v, UINT fallback) {
    if (v.empty()) return fallback;
    char* endPtr = nullptr;
    unsigned long val = std::strtoul(v.c_str(), &endPtr, 10);
    return (endPtr && endPtr != v.c_str()) ? static_cast<UINT>(val) : fallback;
}

bool ReadWholeFileUtf8(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }

    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD totalRead = 0;
    while (totalRead < static_cast<DWORD>(sz.QuadPart)) {
        DWORD chunk = 0;
        if (!ReadFile(h, out.data() + totalRead,
                      static_cast<DWORD>(sz.QuadPart) - totalRead, &chunk, nullptr) || chunk == 0) {
            break;
        }
        totalRead += chunk;
    }
    CloseHandle(h);
    out.resize(totalRead);
    return !out.empty();
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data) {
    std::wstring tmpPath = path + L".tmp";
    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD totalWritten = 0;
    const DWORD toWrite = static_cast<DWORD>(data.size());
    bool ok = true;
    while (totalWritten < toWrite) {
        DWORD chunk = 0;
        if (!WriteFile(h, data.data() + totalWritten, toWrite - totalWritten, &chunk, nullptr) || chunk == 0) {
            ok = false;
            break;
        }
        totalWritten += chunk;
    }
    if (ok) {
        FlushFileBuffers(h);
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        // Fallback direct replace if cross-volume or transient lock
        if (!CopyFileW(tmpPath.c_str(), path.c_str(), FALSE)) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
        DeleteFileW(tmpPath.c_str());
    }
    return true;
}

} // namespace

std::wstring GetConfigFilePath() {
    // Resolve and cache config location ONCE per process so it never probes disk repeatedly
    // and never drifts between exe directory and LocalAppData mid-session.
    static const std::wstring cachedPath = []() -> std::wstring {
        std::wstring exeDir = GetExeDir();
        std::wstring exeCfg = JoinPath(exeDir, L"config.ini");
        DWORD attr = GetFileAttributesW(exeCfg.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            // Existing config next to exe: prefer it if writable
            HANDLE h = CreateFileW(exeCfg.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                CloseHandle(h);
                return exeCfg;
            }
        } else if (IsDirectoryWritable(exeDir)) {
            return exeCfg;
        }

        PWSTR appData = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
            std::wstring dir = JoinPath(appData, L"DCscreenshot");
            CoTaskMemFree(appData);
            EnsureDirectoryExists(dir);
            return JoinPath(dir, L"config.ini");
        }
        return exeCfg;
    }();
    return cachedPath;
}

bool ConfigFileExists() {
    DWORD attr = GetFileAttributesW(GetConfigFilePath().c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::string content;
    if (ReadWholeFileUtf8(GetConfigFilePath(), content)) {
        if (content.size() >= 3 &&
            static_cast<unsigned char>(content[0]) == 0xEF &&
            static_cast<unsigned char>(content[1]) == 0xBB &&
            static_cast<unsigned char>(content[2]) == 0xBF) {
            content.erase(0, 3);
        }

        const char* p = content.data();
        const char* end = p + content.size();
        while (p < end) {
            const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
            const char* lineEnd = nl ? nl : end;
            std::string line = TrimAscii(p, lineEnd);
            p = nl ? (nl + 1) : end;

            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = TrimAscii(line.data(), line.data() + eq);
            std::string val = TrimAscii(line.data() + eq + 1, line.data() + line.size());

            if (key == "HotkeyModifiers") {
                cfg.hotkeyModifiers = ParseUInt(val, cfg.hotkeyModifiers);
            } else if (key == "HotkeyVk") {
                cfg.hotkeyVk = ParseUInt(val, cfg.hotkeyVk);
                if (cfg.hotkeyVk == VK_ADD) cfg.hotkeyVk = VK_OEM_PLUS;
            } else if (key == "RecordHotkeyModifiers") {
                cfg.recordHotkeyModifiers = ParseUInt(val, cfg.recordHotkeyModifiers);
            } else if (key == "RecordHotkeyVk") {
                cfg.recordHotkeyVk = ParseUInt(val, cfg.recordHotkeyVk);
                if (cfg.recordHotkeyVk == VK_ADD) cfg.recordHotkeyVk = VK_OEM_PLUS;
            } else if (key == "RecordFps") {
                int fps = ParseInt(val, 30);
                cfg.recordFps = (fps >= 50) ? 60 : 30;
            } else if (key == "RecordCursor") {
                cfg.recordCursor = ParseBool(val, true);
            } else if (key == "SaveDir") {
                std::wstring w = Utf8ToWide(val);
                if (!w.empty()) cfg.saveDir = w;
            } else if (key == "ImageFormat") {
                cfg.imageFormat = (val == "JPG" || val == "jpg" || val == "JPEG" || val == "1")
                                      ? ImageFormat::JPG
                                      : ImageFormat::PNG;
            } else if (key == "JpgQuality") {
                cfg.jpgQuality = std::clamp(ParseInt(val, 95), 50, 100);
            } else if (key == "SaveToFile") {
                cfg.saveToFile = ParseBool(val, true);
            } else if (key == "CopyToClipboard") {
                cfg.copyToClipboard = ParseBool(val, true);
            } else if (key == "Autostart") {
                cfg.autostart = ParseBool(val, false);
            } else if (key == "HdrToneMapping") {
                cfg.hdrToneMapping = ParseBool(val, false);
            } else if (key == "DeepComponentDetect") {
                cfg.deepComponentDetect = ParseBool(val, true);
            } else if (key == "ShowBalloonOnCapture") {
                cfg.showBalloonOnCapture = ParseBool(val, false);
            } else if (key == "BrushColor") {
                cfg.brushColor = static_cast<COLORREF>(ParseUInt(val, cfg.brushColor));
            } else if (key == "BrushSizeIndex") {
                cfg.brushSizeIndex = std::clamp(ParseInt(val, 1), 0, 2);
            }
        }
    }

    // Sync autostart truth from Windows Registry so UI always reflects actual state
    cfg.autostart = IsAutostartEnabled();
    return cfg;
}

bool SaveConfig(const AppConfig& cfg) {
    std::string out;
    out.reserve(512);
    char numBuf[64]{};

    auto appendKV = [&](const char* k, const char* v) {
        out.append(k);
        out.push_back('=');
        out.append(v);
        out.append("\r\n");
    };
    auto appendUInt = [&](const char* k, unsigned long v) {
        std::snprintf(numBuf, sizeof(numBuf), "%lu", v);
        appendKV(k, numBuf);
    };
    auto appendInt = [&](const char* k, int v) {
        std::snprintf(numBuf, sizeof(numBuf), "%d", v);
        appendKV(k, numBuf);
    };

    out.append("[DCscreenshot]\r\n");
    appendUInt("HotkeyModifiers", cfg.hotkeyModifiers);
    appendUInt("HotkeyVk", cfg.hotkeyVk);
    appendUInt("RecordHotkeyModifiers", cfg.recordHotkeyModifiers);
    appendUInt("RecordHotkeyVk", cfg.recordHotkeyVk);
    std::string saveDirUtf8 = WideToUtf8(cfg.saveDir);
    appendKV("SaveDir", saveDirUtf8.c_str());
    appendKV("ImageFormat", cfg.imageFormat == ImageFormat::JPG ? "JPG" : "PNG");
    appendInt("JpgQuality", cfg.jpgQuality);
    appendInt("RecordFps", cfg.recordFps);
    appendKV("RecordCursor", cfg.recordCursor ? "1" : "0");
    appendKV("SaveToFile", cfg.saveToFile ? "1" : "0");
    appendKV("CopyToClipboard", cfg.copyToClipboard ? "1" : "0");
    appendKV("Autostart", cfg.autostart ? "1" : "0");
    appendKV("HdrToneMapping", cfg.hdrToneMapping ? "1" : "0");
    appendKV("DeepComponentDetect", cfg.deepComponentDetect ? "1" : "0");
    appendKV("ShowBalloonOnCapture", cfg.showBalloonOnCapture ? "1" : "0");
    appendUInt("BrushColor", static_cast<unsigned long>(cfg.brushColor));
    appendInt("BrushSizeIndex", cfg.brushSizeIndex);

    return WriteFileAtomic(GetConfigFilePath(), out);
}

} // namespace dc
