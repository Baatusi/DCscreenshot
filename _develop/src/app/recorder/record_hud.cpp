#include "record_hud.h"
#include "../../common/dpi.h"
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace dc {

namespace {

constexpr const wchar_t* kBorderClassName = L"DCscreenshot_RecordBorder_Wnd";
constexpr const wchar_t* kHudClassName    = L"DCscreenshot_RecordHud_Wnd";

constexpr COLORREF kBorderRecordingColor = RGB(230, 59, 46);
constexpr COLORREF kBorderPausedColor    = RGB(238, 184, 0);

void AddRoundedRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

bool PointInRect(POINT pt, const RECT& r) {
    return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

bool QueryVisualWindowRect(HWND hwnd, RECT& out) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &out, sizeof(out)))) {
        if (out.right > out.left && out.bottom > out.top) return true;
    }
    return GetWindowRect(hwnd, &out) != FALSE && out.right > out.left && out.bottom > out.top;
}

} // namespace

struct RecordHud::HudGdiCache {
    HDC memDC = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    void* bits = nullptr;
    int width = 0;
    int height = 0;
    UINT dpi = 0;
    std::unique_ptr<Gdiplus::FontFamily> fontFamily;
    std::unique_ptr<Gdiplus::Font> font;

    ~HudGdiCache() {
        font.reset();
        fontFamily.reset();
        if (memDC && oldBmp) {
            SelectObject(memDC, oldBmp);
            oldBmp = nullptr;
        }
        if (bmp) {
            DeleteObject(bmp);
            bmp = nullptr;
        }
        if (memDC) {
            DeleteDC(memDC);
            memDC = nullptr;
        }
        bits = nullptr;
    }
};

RecordHud::~RecordHud() {
    Close();
}

bool RecordHud::Show(HINSTANCE hInst, HWND targetWindow, const RECT& initialScreenRect, const RecordHudCallbacks& cbs) {
    Close();
    hInst_ = hInst;
    targetWindow_ = targetWindow;
    currentTargetRect_ = initialScreenRect;
    cbs_ = cbs;
    hoverBtn_ = HudButton::None;
    draggingHud_ = false;
    lastPaused_ = false;
    borderVisible_ = false;
    borderExcludedFromCapture_ = false;
    lastRenderedSec_ = UINT64_MAX;

    WNDCLASSEXW bwc{};
    if (!GetClassInfoExW(hInst_, kBorderClassName, &bwc)) {
        bwc.cbSize = sizeof(bwc);
        bwc.lpfnWndProc = BorderWndProc;
        bwc.hInstance = hInst_;
        bwc.lpszClassName = kBorderClassName;
        RegisterClassExW(&bwc);
    }

    WNDCLASSEXW hwc{};
    if (!GetClassInfoExW(hInst_, kHudClassName, &hwc)) {
        hwc.cbSize = sizeof(hwc);
        hwc.lpfnWndProc = HudStaticWndProc;
        hwc.hInstance = hInst_;
        hwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        hwc.lpszClassName = kHudClassName;
        RegisterClassExW(&hwc);
    }

    // 1. PERF-01: 4 ultra-thin click-through edge strip windows (0-byte DIB, <100 KB DWM footprint even on 4K)
    bool allAffinityOk = true;
    for (int i = 0; i < 4; ++i) {
        borderEdges_[i] = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kBorderClassName,
            L"DCscreenshot Record Border",
            WS_POPUP,
            0, 0, 2, 2,
            nullptr, nullptr, hInst_, nullptr);
        if (borderEdges_[i]) {
            SetWindowLongPtrW(borderEdges_[i], GWLP_USERDATA, static_cast<LONG_PTR>(kBorderRecordingColor));
            SetLayeredWindowAttributes(borderEdges_[i], 0, 230, LWA_ALPHA);
            if (!SetWindowDisplayAffinity(borderEdges_[i], WDA_EXCLUDEFROMCAPTURE)) {
                allAffinityOk = false;
            }
        } else {
            allAffinityOk = false;
        }
    }
    borderExcludedFromCapture_ = allAffinityOk;
    UpdateBorderVisual(currentTargetRect_, false, true);
    SetBorderVisible(true);

    // 2. Compact floating control pill (BUG-10: use bottom - 1 and MonitorFromRect for half-open monitor rects)
    POINT anchor{
        (initialScreenRect.left + initialScreenRect.right) / 2,
        std::max<LONG>(initialScreenRect.top, initialScreenRect.bottom - 1)
    };
    hudDpi_ = GetMonitorDpiAtPoint(anchor);
    hudW_ = ScalePx(192, hudDpi_);
    hudH_ = ScalePx(40, hudDpi_);

    HMONITOR mon = MonitorFromRect(&initialScreenRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT work{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (mon && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
    }

    int gap = ScalePx(10, hudDpi_);
    int hx = initialScreenRect.right - hudW_;
    int hy = initialScreenRect.bottom + gap;
    if (hy + hudH_ > work.bottom - gap) {
        hy = initialScreenRect.top - gap - hudH_;
        if (hy < work.top + gap) {
            hy = work.bottom - gap - hudH_;
        }
    }
    hx = std::clamp<int>(hx, work.left + gap, std::max<int>(work.left + gap, work.right - gap - hudW_));

    hudHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        kHudClassName,
        L"DCscreenshot Record HUD",
        WS_POPUP,
        hx, hy, hudW_, hudH_,
        nullptr, nullptr, hInst_, this);

    if (!hudHwnd_) {
        Close();
        return false;
    }

    SetWindowDisplayAffinity(hudHwnd_, WDA_EXCLUDEFROMCAPTURE);
    UpdateHudVisual(true);
    ShowWindow(hudHwnd_, SW_SHOWNOACTIVATE);

    SetTimer(hudHwnd_, kTimerHudTick, 250, nullptr);
    if (targetWindow_) {
        SetTimer(hudHwnd_, kTimerBorderFollow, 40, nullptr);
    }
    return true;
}

void RecordHud::Close() {
    if (hudHwnd_) {
        KillTimer(hudHwnd_, kTimerHudTick);
        KillTimer(hudHwnd_, kTimerBorderFollow);
        if (GetCapture() == hudHwnd_) ReleaseCapture();
        HWND h = hudHwnd_;
        hudHwnd_ = nullptr;
        DestroyWindow(h);
    }
    for (int i = 0; i < 4; ++i) {
        if (borderEdges_[i]) {
            HWND b = borderEdges_[i];
            borderEdges_[i] = nullptr;
            DestroyWindow(b);
        }
    }
    ReleaseHudResources();
    targetWindow_ = nullptr;
    draggingHud_ = false;
    borderVisible_ = false;
    lastRenderedSec_ = UINT64_MAX;
}

void RecordHud::RefreshNow() {
    if (!hudHwnd_) return;
    bool paused = cbs_.queryPaused ? cbs_.queryPaused(cbs_.ctx) : false;
    if (paused != lastPaused_) {
        lastPaused_ = paused;
        if (borderVisible_) {
            UpdateBorderVisual(currentTargetRect_, paused, true);
        }
    }
    UpdateHudVisual(false);
}

LRESULT CALLBACK RecordHud::BorderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        COLORREF col = static_cast<COLORREF>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        SetDCBrushColor(hdc, col);
        FillRect(hdc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK RecordHud::HudStaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RecordHud* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<RecordHud*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hudHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<RecordHud*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HudWndProc(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void RecordHud::SetBorderVisible(bool visible) {
    if (borderVisible_ == visible) return;
    borderVisible_ = visible;
    const int cmd = visible ? SW_SHOWNOACTIVATE : SW_HIDE;
    for (int i = 0; i < 4; ++i) {
        if (borderEdges_[i]) ShowWindow(borderEdges_[i], cmd);
    }
}

void RecordHud::UpdateBorderVisual(const RECT& targetScreenRect, bool paused, bool colorChanged) {
    if (!borderEdges_[0]) return;
    int tw = targetScreenRect.right - targetScreenRect.left;
    int th = targetScreenRect.bottom - targetScreenRect.top;
    if (tw <= 0 || th <= 0) return;

    POINT dpiPt{
        (targetScreenRect.left + targetScreenRect.right) / 2,
        std::max<LONG>(targetScreenRect.top, targetScreenRect.bottom - 1)
    };
    UINT dpi = GetMonitorDpiAtPoint(dpiPt);
    int t = std::max(2, ScalePx(2, dpi));

    int outerL = targetScreenRect.left - t;
    int outerT = targetScreenRect.top - t;
    int outerR = targetScreenRect.right + t;
    int outerB = targetScreenRect.bottom + t;

    // BUG-11: When WDA_EXCLUDEFROMCAPTURE is active (Win10 2004+ / Win11), clamp outer border inside
    // monitor bounds so full-screen & maximized recordings keep a visible crisp red/amber border!
    if (borderExcludedFromCapture_) {
        HMONITOR mon = MonitorFromRect(&targetScreenRect, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            if (outerL < mi.rcMonitor.left)   outerL = mi.rcMonitor.left;
            if (outerT < mi.rcMonitor.top)    outerT = mi.rcMonitor.top;
            if (outerR > mi.rcMonitor.right)  outerR = mi.rcMonitor.right;
            if (outerB > mi.rcMonitor.bottom) outerB = mi.rcMonitor.bottom;
        }
    }

    int spanW = std::max(t * 2, outerR - outerL);
    int spanH = std::max(t * 2, outerB - outerT);
    int sideH = std::max(1, spanH - t * 2);

    const RECT strips[4] = {
        { outerL,         outerT,         outerL + spanW, outerT + t },          // Top
        { outerL,         outerB - t,     outerL + spanW, outerB },              // Bottom
        { outerL,         outerT + t,     outerL + t,     outerT + t + sideH },  // Left
        { outerR - t,     outerT + t,     outerR,         outerT + t + sideH }   // Right
    };

    const COLORREF col = paused ? kBorderPausedColor : kBorderRecordingColor;
    HDWP hdwp = BeginDeferWindowPos(4);
    for (int i = 0; i < 4; ++i) {
        if (!borderEdges_[i]) continue;
        if (colorChanged) {
            SetWindowLongPtrW(borderEdges_[i], GWLP_USERDATA, static_cast<LONG_PTR>(col));
        }
        int sx = strips[i].left;
        int sy = strips[i].top;
        int sw = std::max<int>(1, strips[i].right - strips[i].left);
        int sh = std::max<int>(1, strips[i].bottom - strips[i].top);
        if (hdwp) {
            hdwp = DeferWindowPos(hdwp, borderEdges_[i], HWND_TOPMOST, sx, sy, sw, sh, SWP_NOACTIVATE);
        } else {
            SetWindowPos(borderEdges_[i], HWND_TOPMOST, sx, sy, sw, sh, SWP_NOACTIVATE);
        }
    }
    if (hdwp) EndDeferWindowPos(hdwp);

    if (colorChanged) {
        for (int i = 0; i < 4; ++i) {
            if (borderEdges_[i]) InvalidateRect(borderEdges_[i], nullptr, FALSE);
        }
    }
}

void RecordHud::EnsureHudResources() {
    if (hudCache_ && hudCache_->width == hudW_ && hudCache_->height == hudH_ && hudCache_->dpi == hudDpi_) {
        return;
    }
    ReleaseHudResources();

    auto* c = new HudGdiCache{};
    c->width = hudW_;
    c->height = hudH_;
    c->dpi = hudDpi_;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = hudW_;
    bmi.bmiHeader.biHeight = -hudH_;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screenDC = GetDC(nullptr);
    c->memDC = CreateCompatibleDC(screenDC);
    c->bmp = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &c->bits, nullptr, 0);
    if (screenDC) ReleaseDC(nullptr, screenDC);

    if (c->memDC && c->bmp && c->bits) {
        c->oldBmp = SelectObject(c->memDC, c->bmp);
        c->fontFamily = std::make_unique<Gdiplus::FontFamily>(L"Segoe UI");
        c->font = std::make_unique<Gdiplus::Font>(
            c->fontFamily.get(), ScaleF(13.0f, hudDpi_), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        hudCache_ = c;
    } else {
        delete c;
    }
}

void RecordHud::ReleaseHudResources() {
    delete hudCache_;
    hudCache_ = nullptr;
}

void RecordHud::UpdateHudVisual(bool force) {
    if (!hudHwnd_ || hudW_ <= 0 || hudH_ <= 0) return;

    bool paused = cbs_.queryPaused ? cbs_.queryPaused(cbs_.ctx) : false;
    uint64_t ms = cbs_.queryElapsedMs ? cbs_.queryElapsedMs(cbs_.ctx) : 0;
    uint64_t totalSec = ms / 1000;
    bool dotBright = paused || ((GetTickCount64() / 500) % 2 == 0);

    // PERF-05: Skip redundant GDI+ redraws when nothing visually changed (0 Hz while paused, 2 Hz while recording)
    if (!force &&
        totalSec == lastRenderedSec_ &&
        dotBright == lastRenderedDotBright_ &&
        paused == lastRenderedPaused_ &&
        hoverBtn_ == lastRenderedHover_) {
        return;
    }

    lastRenderedSec_ = totalSec;
    lastRenderedDotBright_ = dotBright;
    lastRenderedPaused_ = paused;
    lastRenderedHover_ = hoverBtn_;

    UINT dpi = hudDpi_;
    auto S = [&](int dp) { return ScalePx(dp, dpi); };

    const int padX = S(10);
    const int btnH = S(26);
    const int btnY = (hudH_ - btnH) / 2;
    const int pauseW = S(28);
    const int stopW  = S(52);
    const int gap = S(6);

    stopBtnRect_  = RECT{ hudW_ - padX - stopW, btnY, hudW_ - padX, btnY + btnH };
    pauseBtnRect_ = RECT{ stopBtnRect_.left - gap - pauseW, btnY, stopBtnRect_.left - gap, btnY + btnH };

    EnsureHudResources();
    if (!hudCache_ || !hudCache_->memDC || !hudCache_->bits) return;

    std::memset(hudCache_->bits, 0, static_cast<size_t>(hudW_) * static_cast<size_t>(hudH_) * 4);

    {
        Gdiplus::Graphics g(hudCache_->memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        // Dark rounded pill background
        Gdiplus::GraphicsPath bgPath;
        AddRoundedRect(bgPath, 0.5f, 0.5f, static_cast<float>(hudW_ - 1), static_cast<float>(hudH_ - 1), ScaleF(9.0f, dpi));
        Gdiplus::SolidBrush bgBr(Gdiplus::Color(238, 28, 30, 35));
        Gdiplus::Pen borderPen(Gdiplus::Color(80, 255, 255, 255), 1.0f);
        g.FillPath(&bgBr, &bgPath);
        g.DrawPath(&borderPen, &bgPath);

        unsigned mins = static_cast<unsigned>(totalSec / 60);
        unsigned secs = static_cast<unsigned>(totalSec % 60);

        // Recording indicator dot
        float dotR = ScaleF(4.5f, dpi);
        float dotCx = static_cast<float>(padX) + dotR + ScaleF(2.0f, dpi);
        float dotCy = hudH_ * 0.5f;
        Gdiplus::Color dotCol = paused
            ? Gdiplus::Color(255, 255, 204, 0)
            : Gdiplus::Color(dotBright ? 255 : 130, 255, 59, 48);
        Gdiplus::SolidBrush dotBr(dotCol);
        g.FillEllipse(&dotBr, dotCx - dotR, dotCy - dotR, dotR * 2.0f, dotR * 2.0f);

        // Elapsed time text
        wchar_t timeBuf[32]{};
        swprintf_s(timeBuf, L"%02u:%02u", mins, secs);
        Gdiplus::SolidBrush txtBr(Gdiplus::Color(255, 244, 246, 250));
        Gdiplus::StringFormat sf;
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        Gdiplus::RectF txtRect(dotCx + dotR + ScaleF(8.0f, dpi), 0.0f,
                               static_cast<float>(pauseBtnRect_.left - (dotCx + dotR + ScaleF(10.0f, dpi))),
                               static_cast<float>(hudH_));
        if (hudCache_->font) {
            g.DrawString(timeBuf, -1, hudCache_->font.get(), txtRect, &sf, &txtBr);
        }

        // Pause / Resume button
        {
            float x = static_cast<float>(pauseBtnRect_.left);
            float y = static_cast<float>(pauseBtnRect_.top);
            float w = static_cast<float>(pauseBtnRect_.right - pauseBtnRect_.left);
            float h = static_cast<float>(pauseBtnRect_.bottom - pauseBtnRect_.top);
            if (hoverBtn_ == HudButton::PauseResume) {
                Gdiplus::GraphicsPath bp;
                AddRoundedRect(bp, x, y, w, h, ScaleF(5.0f, dpi));
                Gdiplus::SolidBrush hov(Gdiplus::Color(55, 255, 255, 255));
                g.FillPath(&hov, &bp);
            }
            float cx = x + w * 0.5f;
            float cy = y + h * 0.5f;
            Gdiplus::SolidBrush iconBr(Gdiplus::Color(255, 240, 242, 246));
            if (paused) {
                float u = ScaleF(4.8f, dpi);
                Gdiplus::PointF tri[3] = {
                    { cx - u * 0.65f, cy - u },
                    { cx - u * 0.65f, cy + u },
                    { cx + u * 1.0f,  cy }
                };
                g.FillPolygon(&iconBr, tri, 3);
            } else {
                float bw = ScaleF(2.8f, dpi);
                float bh = ScaleF(10.0f, dpi);
                float bgap = ScaleF(3.0f, dpi);
                g.FillRectangle(&iconBr, cx - bgap * 0.5f - bw, cy - bh * 0.5f, bw, bh);
                g.FillRectangle(&iconBr, cx + bgap * 0.5f,      cy - bh * 0.5f, bw, bh);
            }
        }

        // Stop button (red pill with crisp white square)
        {
            float x = static_cast<float>(stopBtnRect_.left);
            float y = static_cast<float>(stopBtnRect_.top);
            float w = static_cast<float>(stopBtnRect_.right - stopBtnRect_.left);
            float h = static_cast<float>(stopBtnRect_.bottom - stopBtnRect_.top);
            Gdiplus::GraphicsPath sp;
            AddRoundedRect(sp, x, y, w, h, ScaleF(5.0f, dpi));
            Gdiplus::SolidBrush stopBg(hoverBtn_ == HudButton::Stop
                ? Gdiplus::Color(255, 255, 82, 72)
                : Gdiplus::Color(255, 232, 56, 48));
            g.FillPath(&stopBg, &sp);

            float sq = ScaleF(8.5f, dpi);
            Gdiplus::SolidBrush sqBr(Gdiplus::Color(255, 255, 255, 255));
            g.FillRectangle(&sqBr, x + (w - sq) * 0.5f, y + (h - sq) * 0.5f, sq, sq);
        }
    }

    HDC screenDC = GetDC(nullptr);
    RECT wr{};
    GetWindowRect(hudHwnd_, &wr);
    POINT ptDst{ wr.left, wr.top };
    POINT ptSrc{ 0, 0 };
    SIZE sz{ hudW_, hudH_ };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hudHwnd_, screenDC, &ptDst, &sz, hudCache_->memDC, &ptSrc, 0, &bf, ULW_ALPHA);
    if (screenDC) ReleaseDC(nullptr, screenDC);
}

void RecordHud::SyncTargetWindowBorder() {
    if (!targetWindow_ || !borderEdges_[0]) return;
    RECT rc{};
    if (!QueryVisualWindowRect(targetWindow_, rc)) {
        SetBorderVisible(false);
        return;
    }
    bool paused = cbs_.queryPaused ? cbs_.queryPaused(cbs_.ctx) : false;
    bool colorChanged = (paused != lastPaused_);
    if (!borderVisible_ || !EqualRect(&rc, &currentTargetRect_) || colorChanged) {
        currentTargetRect_ = rc;
        lastPaused_ = paused;
        UpdateBorderVisual(currentTargetRect_, paused, colorChanged);
        SetBorderVisible(true);
    }
}

RecordHud::HudButton RecordHud::HitTestHud(POINT clientPt) const {
    if (PointInRect(clientPt, stopBtnRect_))  return HudButton::Stop;
    if (PointInRect(clientPt, pauseBtnRect_)) return HudButton::PauseResume;
    return HudButton::None;
}

LRESULT RecordHud::HudWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_DPICHANGED: {
            // BUG-15: Rescale floating pill cleanly when dragged across monitors with different DPI
            UINT newDpi = HIWORD(wParam);
            if (newDpi >= 96 && newDpi != hudDpi_) {
                UINT oldDpi = hudDpi_;
                hudDpi_ = newDpi;
                hudW_ = ScalePx(192, hudDpi_);
                hudH_ = ScalePx(40, hudDpi_);
                if (draggingHud_ && oldDpi > 0) {
                    dragOffset_.x = MulDiv(dragOffset_.x, static_cast<int>(newDpi), static_cast<int>(oldDpi));
                    dragOffset_.y = MulDiv(dragOffset_.y, static_cast<int>(newDpi), static_cast<int>(oldDpi));
                }
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                int nx = suggested ? suggested->left : 0;
                int ny = suggested ? suggested->top : 0;
                if (draggingHud_) {
                    POINT spt{};
                    GetCursorPos(&spt);
                    nx = spt.x - dragOffset_.x;
                    ny = spt.y - dragOffset_.y;
                }
                SetWindowPos(hwnd, HWND_TOPMOST, nx, ny, hudW_, hudH_, SWP_NOACTIVATE);
                UpdateHudVisual(true);
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerHudTick) {
                RefreshNow();
                return 0;
            }
            if (wParam == kTimerBorderFollow) {
                SyncTargetWindowBorder();
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            if (draggingHud_) {
                POINT spt{};
                GetCursorPos(&spt);
                SetWindowPos(hwnd, HWND_TOPMOST,
                             spt.x - dragOffset_.x, spt.y - dragOffset_.y,
                             0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            HudButton hb = HitTestHud(pt);
            if (hb != hoverBtn_) {
                hoverBtn_ = hb;
                UpdateHudVisual(false);
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
            SetCursor(LoadCursorW(nullptr, hb != HudButton::None ? IDC_HAND : IDC_SIZEALL));
            return 0;
        }

        case WM_MOUSELEAVE:
            if (hoverBtn_ != HudButton::None) {
                hoverBtn_ = HudButton::None;
                UpdateHudVisual(false);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            HudButton hb = HitTestHud(pt);
            if (hb == HudButton::PauseResume) {
                if (cbs_.onTogglePause) cbs_.onTogglePause(cbs_.ctx);
                RefreshNow();
                return 0;
            }
            if (hb == HudButton::Stop) {
                if (cbs_.onStop) cbs_.onStop(cbs_.ctx);
                return 0;
            }
            draggingHud_ = true;
            dragOffset_ = pt;
            SetCapture(hwnd);
            return 0;
        }

        case WM_LBUTTONUP:
            if (draggingHud_) {
                draggingHud_ = false;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            return 0;

        case WM_CAPTURECHANGED:
            draggingHud_ = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace dc
