#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <vector>

namespace dc {

inline void EnablePerMonitorV2Dpi() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        auto fn = reinterpret_cast<SetCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            return;
        }
    }
    SetProcessDPIAware();
}

inline UINT GetWindowDpiSafe(HWND hwnd) {
    if (hwnd) {
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi >= 96) return dpi;
    }
    HDC hdc = GetDC(hwnd);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    return dpi >= 96 ? static_cast<UINT>(dpi) : 96;
}

inline UINT GetMonitorDpi(HMONITOR mon) {
    if (mon) {
        UINT dpiX = 96, dpiY = 96;
        if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX >= 96) {
            return dpiX;
        }
    }
    return 96;
}

inline UINT GetMonitorDpiAtPoint(POINT pt) {
    return GetMonitorDpi(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
}

// Pre-enumerated monitor geometry & DPI table (typically 1-4 entries) so hover/paint
// never invokes MonitorFromPoint / GetMonitorInfoW / GetDpiForMonitor per mouse move.
struct MonitorEntry {
    RECT screenRect{};
    RECT localRect{};
    UINT dpi = 96;
};

class MonitorCache {
public:
    void Refresh(int originX, int originY, int virtualW, int virtualH) {
        originX_ = originX;
        originY_ = originY;
        virtualRectLocal_ = RECT{ 0, 0, virtualW, virtualH };
        entries_.clear();

        struct Ctx {
            int ox;
            int oy;
            std::vector<MonitorEntry>* list;
        } ctx{ originX, originY, &entries_ };

        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hMon, HDC, LPRECT, LPARAM lParam) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lParam);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(hMon, &mi)) {
                MonitorEntry e{};
                e.screenRect = mi.rcMonitor;
                e.localRect = RECT{
                    mi.rcMonitor.left - c->ox,
                    mi.rcMonitor.top - c->oy,
                    mi.rcMonitor.right - c->ox,
                    mi.rcMonitor.bottom - c->oy
                };
                e.dpi = GetMonitorDpi(hMon);
                c->list->push_back(e);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
    }

    const MonitorEntry* FindForLocalPoint(POINT localPt) const {
        if (entries_.empty()) return nullptr;
        for (const auto& e : entries_) {
            if (localPt.x >= e.localRect.left && localPt.x < e.localRect.right &&
                localPt.y >= e.localRect.top  && localPt.y < e.localRect.bottom) {
                return &e;
            }
        }
        // Nearest monitor fallback by clamped squared distance
        const MonitorEntry* best = &entries_[0];
        long long bestDist = (1LL << 62);
        for (const auto& e : entries_) {
            long long cx = std::clamp<long long>(localPt.x, e.localRect.left, e.localRect.right);
            long long cy = std::clamp<long long>(localPt.y, e.localRect.top, e.localRect.bottom);
            long long dx = localPt.x - cx;
            long long dy = localPt.y - cy;
            long long d2 = dx * dx + dy * dy;
            if (d2 < bestDist) {
                bestDist = d2;
                best = &e;
            }
        }
        return best;
    }

    RECT GetMonitorRectLocal(POINT localPt) const {
        const MonitorEntry* e = FindForLocalPoint(localPt);
        return e ? e->localRect : virtualRectLocal_;
    }

    UINT GetDpiAtLocal(POINT localPt) const {
        const MonitorEntry* e = FindForLocalPoint(localPt);
        return e ? e->dpi : 96;
    }

    const std::vector<MonitorEntry>& Entries() const { return entries_; }

private:
    int originX_ = 0;
    int originY_ = 0;
    RECT virtualRectLocal_{};
    std::vector<MonitorEntry> entries_;
};

inline int ScalePx(int dp, UINT dpi) {
    return MulDiv(dp, static_cast<int>(dpi), 96);
}

inline float ScaleF(float dp, UINT dpi) {
    return dp * (static_cast<float>(dpi) / 96.0f);
}

inline HFONT CreateUiFont(UINT dpi, int pointSize = 9, int weight = FW_NORMAL, const wchar_t* face = L"Microsoft YaHei UI") {
    LOGFONTW lf{};
    lf.lfHeight = -MulDiv(pointSize, static_cast<int>(dpi), 72);
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    return CreateFontIndirectW(&lf);
}

} // namespace dc
