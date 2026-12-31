#include "window_detect.h"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace dc {

namespace {

inline long long RectArea(const RECT& r) {
    return static_cast<long long>(std::max<LONG>(0, r.right - r.left)) *
           static_cast<long long>(std::max<LONG>(0, r.bottom - r.top));
}

inline bool NearSameRect(const RECT& a, const RECT& b) {
    return std::abs(a.left - b.left) <= 4 &&
           std::abs(a.top - b.top) <= 4 &&
           std::abs(a.right - b.right) <= 4 &&
           std::abs(a.bottom - b.bottom) <= 4;
}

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
           (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 && GetWindowTextLengthW(hwnd) == 0);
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
    long long parentArea;
    int originX;
    int originY;
    std::vector<RECT>* children;
};

bool IsHeaderChromeChildClass(const wchar_t* cls, const RECT& childRect, const RECT& parentRect) {
    if (wcscmp(cls, L"TITLE_BAR_SCAFFOLDING_WINDOW_CLASS") == 0) {
        return true;
    }
    int parentH = parentRect.bottom - parentRect.top;
    int childH  = childRect.bottom - childRect.top;
    int relTop  = childRect.top - parentRect.top;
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

    long long area = static_cast<long long>(w) * static_cast<long long>(h);
    if (area * 100 >= ctx->parentArea * 95) return TRUE;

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
        dw.skipUia = true;
    }

    // P5: do NOT call EnumChildWindows here — lazily enumerate only when cursor actually hovers this window!
    ctx->windows->push_back(std::move(dw));
    return TRUE;
}

} // namespace

void WindowDetector::Snapshot(int originX, int originY, int width, int height, const MonitorCache* monitors) {
    originX_ = originX;
    originY_ = originY;
    width_ = width;
    height_ = height;
    monitors_ = monitors;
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

void WindowDetector::SortAndDeduplicateChildren(DetectedWindow& win) {
    if (win.children.empty()) return;
    std::sort(win.children.begin(), win.children.end(), [](const RECT& a, const RECT& b) {
        return RectArea(a) > RectArea(b);
    });

    std::vector<RECT> unique;
    unique.reserve(win.children.size());
    for (const auto& r : win.children) {
        if (NearSameRect(r, win.rect)) continue;
        bool dup = false;
        for (const auto& u : unique) {
            if (NearSameRect(r, u)) {
                dup = true;
                break;
            }
        }
        if (!dup) unique.push_back(r);
    }
    win.children.swap(unique);
}

void WindowDetector::EnsureChildrenLoaded(DetectedWindow& win) {
    if (win.childrenLoaded) return;
    win.childrenLoaded = true;
    if (!win.hwnd || !IsWindow(win.hwnd)) return;

    ChildEnumCtx cctx{
        win.screenRect,
        RectArea(win.screenRect),
        originX_,
        originY_,
        &win.children
    };
    EnumChildWindows(win.hwnd, EnumChildProc, reinterpret_cast<LPARAM>(&cctx));
    SortAndDeduplicateChildren(win);
}

WindowHitResult WindowDetector::HitTestHierarchyLocal(POINT localPt, bool topLevelOnly) {
    WindowHitResult result;

    // 1. Walk top-level windows strictly in Z-order (front-to-back)
    for (size_t wi = 0; wi < windows_.size(); ++wi) {
        auto& win = windows_[wi];
        if (localPt.x >= win.rect.left && localPt.x < win.rect.right &&
            localPt.y >= win.rect.top  && localPt.y < win.rect.bottom) {

            result.windowId = static_cast<int>(wi);
            result.rects.reserve(topLevelOnly ? 1 : 8);
            // Index 0 is ALWAYS the entire top-level application window
            result.rects.push_back(win.rect);

            if (topLevelOnly) {
                result.defaultLevel = 0;
                return result;
            }

            EnsureChildrenLoaded(win);

            // Children are already pre-sorted descending by area & deduplicated (P8)
            for (const auto& ch : win.children) {
                if (localPt.x >= ch.left && localPt.x < ch.right &&
                    localPt.y >= ch.top  && localPt.y < ch.bottom) {
                    result.rects.push_back(ch);
                }
            }

            // Hybrid WeChat-style default target:
            // - Top title/header zone or outer window rim -> Whole application window (index 0)
            // - Lower / inner content area over a real child component -> Tightest sub-component (last index)
            UINT dpi = monitors_ ? monitors_->GetDpiAtLocal(localPt)
                                 : GetMonitorDpiAtPoint(POINT{ localPt.x + originX_, localPt.y + originY_ });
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

    // 2. Fallback: whole monitor containing cursor (using MonitorCache, P2)
    result.windowId = -1;
    if (monitors_) {
        result.rects.push_back(monitors_->GetMonitorRectLocal(localPt));
    } else {
        result.rects.push_back(RECT{ 0, 0, width_, height_ });
    }
    return result;
}

HWND WindowDetector::GetWindowHwnd(int windowId) const {
    if (windowId < 0 || static_cast<size_t>(windowId) >= windows_.size()) return nullptr;
    return windows_[static_cast<size_t>(windowId)].hwnd;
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
    EnsureChildrenLoaded(win);

    size_t prevCount = win.children.size();
    for (const auto& r : localRects) {
        if (NearSameRect(r, win.rect)) continue;
        bool dup = false;
        for (const auto& existing : win.children) {
            if (NearSameRect(r, existing)) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            win.children.push_back(r);
        }
    }

    if (win.children.size() != prevCount) {
        SortAndDeduplicateChildren(win);
        return true;
    }
    return false;
}

} // namespace dc
