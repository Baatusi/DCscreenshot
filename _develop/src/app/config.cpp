#include "config.h"
#include "../common/path_util.h"
#include "autostart.h"
#include <fstream>
#include <sstream>
#include <algorithm>

namespace dc {

namespace {

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool ParseBool(const std::string& v, bool fallback) {
    if (v == "1" || v == "true" || v == "TRUE" || v == "yes") return true;
    if (v == "0" || v == "false" || v == "FALSE" || v == "no") return false;
    return fallback;
}

int ParseInt(const std::string& v, int fallback) {
    try {
        return std::stoi(v);
    } catch (...) {
        return fallback;
    }
}

UINT ParseUInt(const std::string& v, UINT fallback) {
    try {
        return static_cast<UINT>(std::stoul(v));
    } catch (...) {
        return fallback;
    }
}

} // namespace

std::wstring GetConfigFilePath() {
    std::wstring exeCfg = JoinPath(GetExeDir(), L"config.ini");
    // Check if exe directory is writable; if not (e.g. installed in Program Files), fallback to %APPDATA%\DCscreenshot
    if (IsDirectoryWritable(GetExeDir())) {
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
}

bool ConfigFileExists() {
    DWORD attr = GetFileAttributesW(GetConfigFilePath().c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

AppConfig LoadConfig() {
    AppConfig cfg;
    std::wstring path = GetConfigFilePath();
    std::ifstream in(path, std::ios::binary);
    if (in.is_open()) {
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // Strip UTF-8 BOM if present
        if (content.size() >= 3 &&
            static_cast<unsigned char>(content[0]) == 0xEF &&
            static_cast<unsigned char>(content[1]) == 0xBB &&
            static_cast<unsigned char>(content[2]) == 0xBF) {
            content.erase(0, 3);
        }
        std::istringstream iss(content);
        std::string line;
        while (std::getline(iss, line)) {
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = Trim(line.substr(0, eq));
            std::string val = Trim(line.substr(eq + 1));

            if (key == "HotkeyModifiers") {
                cfg.hotkeyModifiers = ParseUInt(val, cfg.hotkeyModifiers);
            } else if (key == "HotkeyVk") {
                cfg.hotkeyVk = ParseUInt(val, cfg.hotkeyVk);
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
    std::wstring path = GetConfigFilePath();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    std::ostringstream oss;
    oss << "[DCscreenshot]\r\n";
    oss << "HotkeyModifiers=" << cfg.hotkeyModifiers << "\r\n";
    oss << "HotkeyVk=" << cfg.hotkeyVk << "\r\n";
    oss << "SaveDir=" << WideToUtf8(cfg.saveDir) << "\r\n";
    oss << "ImageFormat=" << (cfg.imageFormat == ImageFormat::JPG ? "JPG" : "PNG") << "\r\n";
    oss << "JpgQuality=" << cfg.jpgQuality << "\r\n";
    oss << "SaveToFile=" << (cfg.saveToFile ? "1" : "0") << "\r\n";
    oss << "CopyToClipboard=" << (cfg.copyToClipboard ? "1" : "0") << "\r\n";
    oss << "Autostart=" << (cfg.autostart ? "1" : "0") << "\r\n";
    oss << "HdrToneMapping=" << (cfg.hdrToneMapping ? "1" : "0") << "\r\n";
    oss << "DeepComponentDetect=" << (cfg.deepComponentDetect ? "1" : "0") << "\r\n";
    oss << "ShowBalloonOnCapture=" << (cfg.showBalloonOnCapture ? "1" : "0") << "\r\n";
    oss << "BrushColor=" << static_cast<unsigned long>(cfg.brushColor) << "\r\n";
    oss << "BrushSizeIndex=" << cfg.brushSizeIndex << "\r\n";

    std::string data = oss.str();
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return out.good();
}

} // namespace dc
