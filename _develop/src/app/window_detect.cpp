#include "window_detect.h"
#include "../common/dpi.h"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace dc {

namespace {

bool IntersectRectSimple(const RECT& a, const RECT& b, RECT& out) {
    out.left   = std::max(a.left, b.left);
    out.top    = std::max(a.top, b.top);
    out.right  = std::min(a.right, b.right);
    out.bottom = std::min(a.bottom, b.bottom);
    return (out.right > out.left) && (out.bottom > out.top);
}

bool IsIgnoredSystemClass(HWND hwnd) {
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, 128) <= 0) return false;
    return wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
           wcscmp(cls, L"EdgeUiInputWndClass") == 0 ||
           wcscmp(cls, L"DummyDWMListenerWindow") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 && GetWindowTextLengthW(hwnd) == 0;
}

bool IsWindowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

bool GetVisualWindowRect(HWND hwnd, RECT& out) {
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &out, sizeof(out)))) {
        if (out.right > out.left && out.bottom > out.top) return true;
    }
    return GetWindowRect(hwnd, &out) != FALSE;
}

struct ChildEnumCtx {
    RECT parentScreenRect;
    int originX;
    int originY;
    std::vector<RECT>* children;
};

bool IsHeaderChromeChildClass(const wchar_t* cls, const RECT& childRect, const RECT& parentRect) {
    // Windows 11 title bar scaffolding always belongs to whole-window header
    if (wcscmp(cls, L"TITLE_BAR_SCAFFOLDING_WINDOW_CLASS") == 0) {
        return true;
    }
    int parentH = parentRect.bottom - parentRect.top;
    int childH  = childRect.bottom - childRect.top;
    int relTop  = childRect.top - parentRect.top;
    // Top-docked WinUI/XAML header bars (e.g., Win11 File Explorer tabs + address + command bar)
    // and classic Win32 ReBar/Toolbar headers should select the whole window instead of splitting the header
    bool inTopHeaderBand = (relTop <= 20) && (parentH > 0) && (childH * 100 < parentH * 45);
    if (inTopHeaderBand) {
        if (wcscmp(cls, L"Microsoft.UI.Content.DesktopChildSiteBridge") == 0 ||
            wcscmp(cls, L"Windows.UI.Composition.DesktopWindowContentBridge") == 0 ||
            wcscmp(cls, L"InputSiteWindowClass") == 0 ||
            wcscmp(cls, L"ReBarWindow32") == 0 ||
            wcscmp(cls, L"ToolbarWindow32") == 0 ||
            wcscmp(cls, L"UIRibbonCommandBarDock") == 0 ||
            wcscmp(cls, L"WorkerW") == 0) {
            return true;
        }
    }
    return false;
}

BOOL CALLBACK EnumChildProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<ChildEnumCtx*>(lParam);
    if (!IsWindowVisible(hwnd)) return TRUE;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return TRUE;
    RECT clipped{};
    if (!IntersectRectSimple(rc, ctx->parentScreenRect, clipped)) return TRUE;

    int w = clipped.right - clipped.left;
    int h = clipped.bottom - clipped.top;
    if (w < 16 || h < 16) return TRUE;

    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, 128) > 0) {
        if (IsHeaderChromeChildClass(cls, clipped, ctx->parentScreenRect)) {
            return TRUE;
        }
    }

    RECT local{
        clipped.left - ctx->originX,
        clipped.top - ctx->originY,
        clipped.right - ctx->originX,
        clipped.bottom - ctx->originY
    };
    ctx->children->push_back(local);
    return TRUE;
}

struct TopEnumCtx {
    DWORD selfPid;
    RECT virtualScreenRect;
    int originX;
    int originY;
    std::vector<DetectedWindow>* windows;
};

BOOL CALLBACK EnumTopProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<TopEnumCtx*>(lParam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->selfPid) return TRUE;

    if (IsWindowCloaked(hwnd)) return TRUE;
    if (IsIgnoredSystemClass(hwnd)) return TRUE;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags)) {
            if ((flags & LWA_ALPHA) && alpha == 0) return TRUE;
        }
        // Ignore click-through transparent HUD overlays
        if (exStyle & WS_EX_TRANSPARENT) return TRUE;
    }

    RECT rc{};
    if (!GetVisualWindowRect(hwnd, rc)) return TRUE;

    RECT clipped{};
    if (!IntersectRectSimple(rc, ctx->virtualScreenRect, clipped)) return TRUE;

    int w = clipped.right - clipped.left;
    int h = clipped.bottom - clipped.top;
    if (w < 10 || h < 10) return TRUE;

    DetectedWindow dw;
    dw.hwnd = hwnd;
    dw.screenRect = clipped;
    dw.rect = RECT{
        clipped.left - ctx->originX,
        clipped.top - ctx->originY,
        clipped.right - ctx->originX,
        clipped.bottom - ctx->originY
    };
    wchar_t topCls[128]{};
    if (GetClassNameW(hwnd, topCls, 128) > 0 && wcscmp(topCls, L"CabinetWClass") == 0) {
        // File Explorer already exposes clean Win32 body panes while keeping its top 204px WinUI bar as whole-window
        dw.skipUia = true;
    }

    ChildEnumCtx cctx{ clipped, ctx->originX, ctx->originY, &dw.children };
    EnumChildWindows(hwnd, EnumChildProc, reinterpret_cast<LPARAM>(&cctx));

    ctx->windows->push_back(std::move(dw));
    return TRUE;
}

} // namespace

void WindowDetector::Snapshot(int originX, int originY, int width, int height) {
    originX_ = originX;
    originY_ = originY;
    width_ = width;
    height_ = height;
    windows_.clear();
    windows_.reserve(64);

    TopEnumCtx ctx{};
    ctx.selfPid = GetCurrentProcessId();
    ctx.virtualScreenRect = RECT{ originX, originY, originX + width, originY + height };
    ctx.originX = originX;
    ctx.originY = originY;
    ctx.windows = &windows_;

    EnumWindows(EnumTopProc, reinterpret_cast<LPARAM>(&ctx));
}

WindowHitResult WindowDetector::HitTestHierarchyLocal(POINT localPt) const {
    WindowHitResult result;

    auto rectArea = [](const RECT& r) -> long long {
        return static_cast<long long>(std::max<LONG>(0, r.right - r.left)) *
               static_cast<long long>(std::max<LONG>(0, r.bottom - r.top));
    };

    auto nearSameRect = [](const RECT& a, const RECT& b) -> bool {
        return std::abs(a.left - b.left) <= 4 &&
               std::abs(a.top - b.top) <= 4 &&
               std::abs(a.right - b.right) <= 4 &&
               std::abs(a.bottom - b.bottom) <= 4;
    };

    // 1. Walk top-level windows strictly in Z-order (front-to-back)
    for (size_t wi = 0; wi < windows_.size(); ++wi) {
        const auto& win = windows_[wi];
        if (localPt.x >= win.rect.left && localPt.x < win.rect.right &&
            localPt.y >= win.rect.top  && localPt.y < win.rect.bottom) {

            result.windowId = static_cast<int>(wi);
            // Index 0 is ALWAYS the entire top-level application window
            result.rects.push_back(win.rect);

            // Collect distinct nested sub-regions for optional mouse-wheel / Tab drill-down
            long long parentArea = rectArea(win.rect);
            std::vector<RECT> subRects;
            for (const auto& ch : win.children) {
                if (localPt.x >= ch.left && localPt.x < ch.right &&
                    localPt.y >= ch.top  && localPt.y < ch.bottom) {
                    long long a = rectArea(ch);
                    if (a > 0 && a * 100 < parentArea * 95) {
                        subRects.push_back(ch);
                    }
                }
            }

            std::sort(subRects.begin(), subRects.end(), [&](const RECT& a, const RECT& b) {
                return rectArea(a) > rectArea(b);
            });

            for (const auto& sr : subRects) {
                bool dup = false;
                for (const auto& existing : result.rects) {
                    if (nearSameRect(sr, existing)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    result.rects.push_back(sr);
                }
            }

            // Hybrid WeChat-style default target:
            // - Top title/header zone or outer window rim -> Whole application window (index 0)
            // - Lower / inner content area over a real child component -> Tightest sub-component (last index)
            UINT dpi = GetMonitorDpiAtPoint(POINT{ localPt.x + originX_, localPt.y + originY_ });
            int winH = win.rect.bottom - win.rect.top;
            int headerZonePx = std::min(ScalePx(52, dpi), winH / 4);
            int rimPx = ScalePx(10, dpi);

            bool inTopHeader = (localPt.y - win.rect.top) < headerZonePx;
            bool onOuterRim =
                (localPt.x - win.rect.left) < rimPx ||
                (win.rect.right - localPt.x) <= rimPx ||
                (win.rect.bottom - localPt.y) <= rimPx;

            if (inTopHeader || onOuterRim || result.rects.size() <= 1) {
                result.defaultLevel = 0;
            } else {
                result.defaultLevel = static_cast<int>(result.rects.size()) - 1;
            }
            return result;
        }
    }

    // 2. Fallback: whole monitor containing cursor
    result.windowId = -1;
    POINT screenPt{ localPt.x + originX_, localPt.y + originY_ };
    HMONITOR mon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    if (mon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            result.rects.push_back(RECT{
                mi.rcMonitor.left - originX_,
                mi.rcMonitor.top - originY_,
                mi.rcMonitor.right - originX_,
                mi.rcMonitor.bottom - originY_
            });
            return result;
        }
    }

    result.rects.push_back(RECT{ 0, 0, width_, height_ });
    return result;
}

RECT WindowDetector::HitTestLocal(POINT localPt) const {
    auto res = HitTestHierarchyLocal(localPt);
    if (res.rects.empty()) return RECT{ 0, 0, width_, height_ };
    int idx = std::clamp(res.defaultLevel, 0, static_cast<int>(res.rects.size()) - 1);
    return res.rects[idx];
}

bool WindowDetector::GetWindowForUia(int windowId, HWND& outHwnd, RECT& outScreenRect) const {
    if (windowId < 0 || static_cast<size_t>(windowId) >= windows_.size()) return false;
    const auto& win = windows_[static_cast<size_t>(windowId)];
    if (win.skipUia || !win.hwnd) return false;
    outHwnd = win.hwnd;
    outScreenRect = win.screenRect;
    return true;
}

bool WindowDetector::MergeUiaRects(int windowId, const std::vector<RECT>& localRects) {
    if (windowId < 0 || static_cast<size_t>(windowId) >= windows_.size() || localRects.empty()) {
        return false;
    }
    auto& win = windows_[static_cast<size_t>(windowId)];
    auto nearSame = [](const RECT& a, const RECT& b) {
        return std::abs(a.left - b.left) <= 4 &&
               std::abs(a.top - b.top) <= 4 &&
               std::abs(a.right - b.right) <= 4 &&
               std::abs(a.bottom - b.bottom) <= 4;
    };

    bool addedAny = false;
    for (const auto& r : localRects) {
        if (nearSame(r, win.rect)) continue;
        bool dup = false;
        for (const auto& existing : win.children) {
            if (nearSame(r, existing)) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            win.children.push_back(r);
            addedAny = true;
        }
    }
    return addedAny;
}

} // namespace dc
