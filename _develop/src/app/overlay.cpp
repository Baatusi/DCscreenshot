#include "overlay.h"
#include "resource.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace dc {

namespace {

constexpr const wchar_t* kOverlayClassName = L"DCscreenshot_CaptureOverlay_Wnd";

inline bool IsRectNonEmpty(const RECT& r) {
    return r.right > r.left && r.bottom > r.top;
}

inline bool RectsIntersect(const RECT& a, const RECT& b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

inline bool PointInRectInclusive(POINT pt, const RECT& r) {
    return pt.x >= r.left && pt.x <= r.right && pt.y >= r.top && pt.y <= r.bottom;
}

inline bool NearSameRect(const RECT& a, const RECT& b) {
    return std::abs(a.left - b.left) <= 4 &&
           std::abs(a.top - b.top) <= 4 &&
           std::abs(a.right - b.right) <= 4 &&
           std::abs(a.bottom - b.bottom) <= 4;
}

void AddRoundedRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillRoundedRect(Gdiplus::Graphics& g, const Gdiplus::Brush& brush, float x, float y, float w, float h, float r) {
    Gdiplus::GraphicsPath path;
    AddRoundedRectPath(path, x, y, w, h, r);
    g.FillPath(&brush, &path);
}

void DrawRoundedRect(Gdiplus::Graphics& g, const Gdiplus::Pen& pen, float x, float y, float w, float h, float r) {
    Gdiplus::GraphicsPath path;
    AddRoundedRectPath(path, x, y, w, h, r);
    g.DrawPath(&pen, &path);
}

void CopyTextToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* p = GlobalLock(hMem);
        if (p) {
            std::memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hMem);
            if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

// Fast 32-bit BGRX dim helper (P3 + S3): 2 multiplies per pixel, no full-screen dim bitmap needed
#pragma optimize("t", on)
inline void DimSpan32(uint32_t* dst, const uint32_t* src, int count) {
    for (int i = 0; i < count; ++i) {
        uint32_t p = src[i];
        uint32_t rb = (((p & 0x00FF00FFu) * 132u) >> 8) & 0x00FF00FFu;
        uint32_t g  = (((p & 0x0000FF00u) * 132u) >> 8) & 0x0000FF00u;
        dst[i] = rb | g | 0xFF000000u;
    }
}
#pragma optimize("", on)

} // namespace

CaptureOverlay::~CaptureOverlay() {
    Cleanup();
}

bool CaptureOverlay::Start(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
                           OverlayFinishFn onFinish, void* finishCtx,
                           bool excludeFromCapture) {
    return StartInternal(OverlayMode::Screenshot, hInst, ownerHwnd, cfg, onFinish, nullptr, finishCtx,
                         excludeFromCapture);
}

bool CaptureOverlay::StartForRecord(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
                                    RecordSelectFinishFn onFinish, void* finishCtx,
                                    bool excludeFromCapture) {
    return StartInternal(OverlayMode::RecordSelect, hInst, ownerHwnd, cfg, nullptr, onFinish, finishCtx,
                         excludeFromCapture);
}

bool CaptureOverlay::StartInternal(OverlayMode mode, HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
                                   OverlayFinishFn onShotFinish, RecordSelectFinishFn onRecFinish, void* finishCtx,
                                   bool excludeFromCapture) {
    if (IsActive()) return false;

    mode_ = mode;
    hInst_ = hInst;
    ownerHwnd_ = ownerHwnd;
    cfg_ = cfg;
    onFinish_ = onShotFinish;
    onRecordFinish_ = onRecFinish;
    finishCtx_ = finishCtx;
    selectedRecordHwnd_ = nullptr;
    recordDragMonitorBounds_ = RECT{};

    brushColor_ = cfg.brushColor;
    brushSizeIndex_ = std::clamp(cfg.brushSizeIndex, 0, 2);
    brushMode_ = false;
    releasingCapture_ = false;
    strokes_.clear();
    currentStroke_.points.clear();
    InvalidateStrokeCache();
    toolButtons_.clear();
    mainBarRect_ = RECT{};
    subBarRect_ = RECT{};
    hoverAction_ = ToolAction::None;
    flashText_.clear();
    flashUntilTick_ = 0;
    prevActiveRect_ = RECT{};
    prevShowHandles_ = false;
    prevBadgeRect_ = RECT{};
    prevBadgeText_.clear();
    prevMagRect_ = RECT{};
    prevMainBarRect_ = RECT{};
    prevSubBarRect_ = RECT{};
    prevBrushCursorRect_ = RECT{};
    initialFullPaintDone_ = false;
    cachedBadgeMeasureText_.clear();
    cachedBadgeMeasureDpi_ = 0;
    cachedBadgeMeasureSize_ = SIZE{};

    // Capture screen BEFORE creating overlay
    if (!CaptureVirtualScreen(cfg_.hdrToneMapping, screen_)) {
        return false;
    }

    // P2: Pre-cache all monitor bounds and effective DPIs once
    monitors_.Refresh(screen_.originX, screen_.originY, screen_.width, screen_.height);

    // P5: Snapshot top-level windows in Z-order (child HWNDs are loaded lazily on hover!)
    detector_.Snapshot(screen_.originX, screen_.originY, screen_.width, screen_.height, &monitors_);

    // Prepare cached offscreen DCs with a 32-bit top-down DIBSection backbuffer (S3 + B8)
    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        Cleanup();
        return false;
    }

    origDC_ = CreateCompatibleDC(screenDC);
    backDC_ = CreateCompatibleDC(screenDC);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = screen_.width;
    bmi.bmiHeader.biHeight = -screen_.height; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* backBits = nullptr;
    backBmp_ = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &backBits, nullptr, 0);
    ReleaseDC(nullptr, screenDC);

    if (!origDC_ || !backDC_ || !backBmp_ || !backBits) {
        Cleanup();
        return false;
    }

    backPixels_ = static_cast<uint32_t*>(backBits);
    origOld_ = SelectObject(origDC_, screen_.hBitmap);
    backOld_ = SelectObject(backDC_, backBmp_);

    // P6: Initialize cached GDI+ FontFamily & StringFormat once
    uiFontFamily_ = std::make_unique<Gdiplus::FontFamily>(L"Microsoft YaHei UI");
    if (!uiFontFamily_->IsAvailable()) {
        uiFontFamily_ = std::make_unique<Gdiplus::FontFamily>(L"Segoe UI");
    }
    noWrapFormat_ = std::make_unique<Gdiplus::StringFormat>();
    noWrapFormat_->SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    noWrapFormat_->SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    fontCache_.clear();

    // Register window class once (without redundant CS_HREDRAW|CS_VREDRAW)
    WNDCLASSEXW wc{};
    if (!GetClassInfoExW(hInst_, kOverlayClassName, &wc)) {
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClassName;
        RegisterClassExW(&wc);
    }

    // Initialize cursor & hover window rect immediately
    POINT screenPt{};
    GetCursorPos(&screenPt);
    cursorLocal_ = POINT{
        std::clamp<LONG>(screenPt.x - screen_.originX, 0, std::max(0, screen_.width - 1)),
        std::clamp<LONG>(screenPt.y - screen_.originY, 0, std::max(0, screen_.height - 1))
    };
    state_ = State::Hovering;
    hoverWindowId_ = -2;
    hoverLevel_ = 0;
    hoverLevelCount_ = 1;
    hoverManualOverride_ = false;
    selRect_ = RECT{};
    UpdateHoverTarget(cursorLocal_, true, false);

    // Create popup hidden first so DWM never composites an uninitialized surface or rebuilds
    // a visible redirection bitmap mid-frame when display affinity is configured.
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"DCscreenshot Overlay",
        WS_POPUP,
        screen_.originX, screen_.originY,
        screen_.width, screen_.height,
        nullptr, nullptr, hInst_, this);

    if (!hwnd_) {
        Cleanup();
        return false;
    }

    // BUG-12: Only enable WDA_EXCLUDEFROMCAPTURE when an active MP4 recording is running, and apply
    // it BEFORE showing the window so normal screenshots incur zero DWM protected-surface churn.
    if (excludeFromCapture) {
        SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
    }

    if (mode_ == OverlayMode::Screenshot && cfg_.deepComponentDetect) {
        uiaScanner_.Start(hwnd_, WM_APP_UIA_RESULT, screen_.originX, screen_.originY);
        UpdateHoverTarget(cursorLocal_, true, true);
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, screen_.originX, screen_.originY,
                 screen_.width, screen_.height, SWP_SHOWWINDOW);
    if (!initialFullPaintDone_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateWindow(hwnd_);
    }
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    return true;
}

void CaptureOverlay::Cancel() {
    if (!hwnd_) return;
    OverlayMode mode = mode_;
    auto shotCb = onFinish_;
    auto recCb  = onRecordFinish_;
    void* ctx = finishCtx_;
    COLORREF col = brushColor_;
    int sz = brushSizeIndex_;
    Cleanup();
    if (mode == OverlayMode::RecordSelect) {
        if (recCb) recCb(ctx, RecordSelectResult{});
    } else if (shotCb) {
        shotCb(ctx, false, false, ExportResult{}, col, sz);
    }
}

void CaptureOverlay::ConfirmAndExport() {
    if (!hwnd_) return;
    RECT finalSel = selRect_;
    if (finalSel.right - finalSel.left < 1 || finalSel.bottom - finalSel.top < 1) {
        Cancel();
        return;
    }

    // BUG-08: If the user explicitly selected a target window and it closed or minimized before confirm,
    // return cleanly to Hovering instead of silently recording the desktop behind it.
    if (mode_ == OverlayMode::RecordSelect && selectedRecordHwnd_ != nullptr &&
        (!IsWindow(selectedRecordHwnd_) || IsIconic(selectedRecordHwnd_))) {
        RECT oldSel = selRect_;
        selectedRecordHwnd_ = nullptr;
        selRect_ = RECT{};
        toolButtons_.clear();
        mainBarRect_ = RECT{};
        subBarRect_ = RECT{};
        state_ = State::Hovering;
        flashText_ = L"目标窗口已关闭或最小化，请重新选择";
        flashUntilTick_ = GetTickCount() + 1800;
        SetTimer(hwnd_, kTimerFlashExpire, 1850, nullptr);
        UpdateHoverTarget(cursorLocal_, true, false);
        InvalidateRectClamped(oldSel, ScalePx(10, GetDpiAtLocal(cursorLocal_)));
        InvalidateDirtyOverlay(true);
        return;
    }

    // Hide overlay immediately so user gets instant snappy feedback
    ShowWindow(hwnd_, SW_HIDE);

    if (mode_ == OverlayMode::RecordSelect) {
        RecordSelectResult rec{};
        rec.confirmed = true;
        rec.screenRect = RECT{
            finalSel.left + screen_.originX,
            finalSel.top + screen_.originY,
            finalSel.right + screen_.originX,
            finalSel.bottom + screen_.originY
        };
        if (selectedRecordHwnd_ && IsWindow(selectedRecordHwnd_)) {
            rec.targetWindow = selectedRecordHwnd_;
        } else {
            rec.targetMonitor = MonitorFromRect(&rec.screenRect, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (rec.targetMonitor && GetMonitorInfoW(rec.targetMonitor, &mi)) {
                // BUG-08: Clamp both screenRect (for HUD border) and cropRectInMonitor to target monitor
                rec.screenRect.left   = std::clamp<LONG>(rec.screenRect.left,   mi.rcMonitor.left, mi.rcMonitor.right);
                rec.screenRect.top    = std::clamp<LONG>(rec.screenRect.top,    mi.rcMonitor.top,  mi.rcMonitor.bottom);
                rec.screenRect.right  = std::clamp<LONG>(rec.screenRect.right,  mi.rcMonitor.left, mi.rcMonitor.right);
                rec.screenRect.bottom = std::clamp<LONG>(rec.screenRect.bottom, mi.rcMonitor.top,  mi.rcMonitor.bottom);
                rec.cropRectInMonitor = RECT{
                    rec.screenRect.left   - mi.rcMonitor.left,
                    rec.screenRect.top    - mi.rcMonitor.top,
                    rec.screenRect.right  - mi.rcMonitor.left,
                    rec.screenRect.bottom - mi.rcMonitor.top
                };
            }
        }
        auto recCb = onRecordFinish_;
        void* ctx = finishCtx_;
        Cleanup();
        if (recCb) recCb(ctx, rec);
        return;
    }

    ExportResult immediate{};
    bool asyncSaveStarted = ExportScreenshotAsync(
        screen_, finalSel, strokes_, cfg_, ownerHwnd_, ownerHwnd_, WM_APP_SAVE_DONE, immediate);

    auto cb = onFinish_;
    void* ctx = finishCtx_;
    COLORREF col = brushColor_;
    int sz = brushSizeIndex_;
    Cleanup();
    if (cb) {
        cb(ctx, true, asyncSaveStarted, immediate, col, sz);
    }
}

void CaptureOverlay::Cleanup() {
    uiaScanner_.Stop();
    onFinish_ = nullptr;
    onRecordFinish_ = nullptr;
    finishCtx_ = nullptr;
    selectedRecordHwnd_ = nullptr;

    if (hwnd_) {
        KillTimer(hwnd_, kTimerFlashExpire);
        if (GetCapture() == hwnd_) {
            releasingCapture_ = true;
            ReleaseCapture();
            releasingCapture_ = false;
        }
        HWND h = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(h);
    }
    if (backDC_) {
        if (backOld_) SelectObject(backDC_, backOld_);
        DeleteDC(backDC_);
        backDC_ = nullptr;
        backOld_ = nullptr;
    }
    if (backBmp_) {
        DeleteObject(backBmp_);
        backBmp_ = nullptr;
        backPixels_ = nullptr;
    }
    if (origDC_) {
        if (origOld_) SelectObject(origDC_, origOld_);
        DeleteDC(origDC_);
        origDC_ = nullptr;
        origOld_ = nullptr;
    }

    strokeCacheBmp_.reset();
    strokeCacheDirty_ = true;
    fontCache_.clear();
    noWrapFormat_.reset();
    uiFontFamily_.reset();

    screen_.Release();
    strokes_.clear();
    currentStroke_.points.clear();
    toolButtons_.clear();
}

const CaptureOverlay::DpiFontSet& CaptureOverlay::GetFontsForDpi(UINT dpi) {
    for (const auto& entry : fontCache_) {
        if (entry.dpi == dpi) return entry;
    }
    DpiFontSet fs;
    fs.dpi = dpi;
    fs.badgeFont = std::make_unique<Gdiplus::Font>(
        uiFontFamily_.get(), ScaleF(11.5f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    fs.magFont = std::make_unique<Gdiplus::Font>(
        uiFontFamily_.get(), ScaleF(10.0f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    fontCache_.push_back(std::move(fs));
    return fontCache_.back();
}

LRESULT CALLBACK CaptureOverlay::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CaptureOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<CaptureOverlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<CaptureOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->WndProc(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CaptureOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            OnPaint();
            return 0;
        case WM_MOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnMouseMove(pt);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonDown(pt);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonUp(pt);
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonDblClk(pt);
            return 0;
        }
        case WM_RBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnRButtonUp(pt);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            OnMouseWheel(delta);
            return 0;
        }
        case WM_APP_UIA_RESULT:
            OnUiaResultsReady();
            return 0;
        case WM_TIMER:
            if (wParam == kTimerFlashExpire) {
                KillTimer(hwnd, kTimerFlashExpire);
                flashText_.clear();
                flashUntilTick_ = 0;
                InvalidateRectClamped(prevMagRect_, 4);
                InvalidateDirtyOverlay(false);
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
            Cancel();
            return 0;
        case WM_KEYDOWN:
            OnKeyDown(wParam);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                UpdateCursor(cursorLocal_);
                return TRUE;
            }
            break;
        case WM_CAPTURECHANGED:
            // B11: Skip if we ourselves initiated ReleaseCapture() inside OnLButtonUp/Cleanup
            if (!releasingCapture_ &&
                (state_ == State::DraggingNew || state_ == State::Moving ||
                 state_ == State::Resizing || state_ == State::Drawing)) {
                if (state_ == State::Drawing && !currentStroke_.points.empty()) {
                    strokes_.push_back(std::move(currentStroke_));
                    currentStroke_.points.clear();
                    RasterizeStrokeToCache(strokes_.back());
                }
                if (selRect_.right > selRect_.left && selRect_.bottom > selRect_.top) {
                    state_ = State::Selected;
                    UpdateToolbarLayout();
                } else {
                    state_ = State::Hovering;
                }
                InvalidateDirtyOverlay(true);
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

RECT CaptureOverlay::NormalizeClamped(POINT a, POINT b) const {
    return NormalizeClampedToRect(a, b, RECT{ 0, 0, screen_.width, screen_.height });
}

RECT CaptureOverlay::NormalizeClampedToRect(POINT a, POINT b, const RECT& bounds) const {
    RECT r;
    r.left   = std::clamp<LONG>(std::min(a.x, b.x), bounds.left, bounds.right);
    r.top    = std::clamp<LONG>(std::min(a.y, b.y), bounds.top, bounds.bottom);
    r.right  = std::clamp<LONG>(std::max(a.x, b.x), bounds.left, bounds.right);
    r.bottom = std::clamp<LONG>(std::max(a.y, b.y), bounds.top, bounds.bottom);
    return r;
}

std::wstring CaptureOverlay::FormatBadgeText(const RECT& r) const {
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    wchar_t buf[80]{};
    if (mode_ == OverlayMode::RecordSelect) {
        bool isWin = (state_ == State::Hovering) ? (detector_.GetWindowHwnd(hoverWindowId_) != nullptr)
                                                 : (selectedRecordHwnd_ != nullptr);
        swprintf_s(buf, L"%d × %d · %ls", w, h, isWin ? L"窗口录屏" : L"区域录屏");
    } else {
        swprintf_s(buf, L"%d × %d", w, h);
    }
    return buf;
}

float CaptureOverlay::CurrentBrushWidthPx(UINT dpi) const {
    static constexpr float kDpWidths[3] = { 2.5f, 5.5f, 11.0f };
    int idx = std::clamp(brushSizeIndex_, 0, 2);
    return std::max(2.0f, ScaleF(kDpWidths[idx], dpi));
}

RECT CaptureOverlay::CurrentActiveRect() const {
    if (state_ == State::Hovering || (state_ == State::DraggingNew && !movedEnoughForDrag_)) {
        return hoverRect_;
    }
    return selRect_;
}

SIZE CaptureOverlay::MeasureBadgeBox(const std::wstring& text, UINT dpi) const {
    if (text == cachedBadgeMeasureText_ && dpi == cachedBadgeMeasureDpi_ &&
        cachedBadgeMeasureSize_.cx > 0 && cachedBadgeMeasureSize_.cy > 0) {
        return cachedBadgeMeasureSize_;
    }

    int bw = ScalePx(76, dpi);
    int bh = ScalePx(26, dpi);
    if (backDC_ && !text.empty()) {
        Gdiplus::Graphics g(backDC_);
        const auto& fonts = const_cast<CaptureOverlay*>(this)->GetFontsForDpi(dpi);
        Gdiplus::RectF textBox{};
        if (g.MeasureString(text.c_str(), -1, fonts.badgeFont.get(), Gdiplus::PointF(0.0f, 0.0f), &textBox) == Gdiplus::Ok) {
            float padX = ScaleF(8.0f, dpi);
            float padY = ScaleF(4.0f, dpi);
            bw = static_cast<int>(std::ceil(textBox.Width + padX * 2.0f)) + 2;
            bh = static_cast<int>(std::ceil(textBox.Height + padY * 2.0f)) + 2;
        }
    }

    cachedBadgeMeasureText_ = text;
    cachedBadgeMeasureDpi_ = dpi;
    cachedBadgeMeasureSize_ = SIZE{ bw, bh };
    return cachedBadgeMeasureSize_;
}

RECT CaptureOverlay::ComputeBadgeRect(const RECT& r) const {
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return RECT{};

    UINT dpi = GetDpiAtLocal(POINT{ r.left, r.top });
    std::wstring text = FormatBadgeText(r);
    SIZE box = MeasureBadgeBox(text, dpi);
    int estW = box.cx;
    int estH = box.cy;
    int gap  = ScalePx(6, dpi);

    RECT mon = GetMonitorRectLocal(POINT{ r.left, r.top });
    int bx = r.left;
    int by = r.top - estH - gap;
    if (by < mon.top + gap) {
        by = r.top + gap;
        bx = r.left + gap;
    }
    if (bx + estW > mon.right - gap) bx = mon.right - gap - estW;
    if (bx < mon.left + gap) bx = mon.left + gap;
    return RECT{ bx, by, bx + estW, by + estH };
}

RECT CaptureOverlay::ComputeMagnifierRect(POINT pt) const {
    if (state_ != State::Hovering && state_ != State::DraggingNew && state_ != State::Resizing) {
        return RECT{};
    }
    UINT dpi = GetDpiAtLocal(pt);
    constexpr int sampleW = 21;
    constexpr int sampleH = 15;
    const int zoom   = std::max(6, ScalePx(8, dpi));
    const int totalW = sampleW * zoom;
    const int totalH = sampleH * zoom + ScalePx(44, dpi);
    const int offset = ScalePx(18, dpi);
    const int margin = ScalePx(8, dpi);

    RECT mon = GetMonitorRectLocal(pt);
    int mx = pt.x + offset;
    int my = pt.y + offset;
    if (mx + totalW > mon.right - margin) mx = pt.x - offset - totalW;
    if (my + totalH > mon.bottom - margin) my = pt.y - offset - totalH;
    if (mx < mon.left + margin) mx = mon.left + margin;
    if (my < mon.top + margin) my = mon.top + margin;
    return RECT{ mx, my, mx + totalW, my + totalH };
}

RECT CaptureOverlay::ComputeBrushCursorRect(POINT pt) const {
    if (!brushMode_ || (state_ != State::Selected && state_ != State::Drawing)) return RECT{};
    if (!PointInRectInclusive(pt, selRect_)) return RECT{};
    if (PointInRectInclusive(pt, mainBarRect_) || PointInRectInclusive(pt, subBarRect_)) return RECT{};

    UINT dpi = GetDpiAtLocal(pt);
    int r = static_cast<int>(std::ceil(std::max(2.5f, CurrentBrushWidthPx(dpi) * 0.5f))) + 4;
    return RECT{ pt.x - r, pt.y - r, pt.x + r, pt.y + r };
}

void CaptureOverlay::InvalidateRectClamped(const RECT& r, int inflatePx) {
    if (!hwnd_ || !IsRectNonEmpty(r)) return;
    RECT rc{
        std::clamp<LONG>(r.left - inflatePx, 0, screen_.width),
        std::clamp<LONG>(r.top - inflatePx, 0, screen_.height),
        std::clamp<LONG>(r.right + inflatePx, 0, screen_.width),
        std::clamp<LONG>(r.bottom + inflatePx, 0, screen_.height)
    };
    if (IsRectNonEmpty(rc)) {
        InvalidateRect(hwnd_, &rc, FALSE);
    }
}

void CaptureOverlay::InvalidateBorderStrips(const RECT& r, int pad) {
    if (!IsRectNonEmpty(r)) return;
    InvalidateRectClamped(RECT{ r.left - pad, r.top - pad, r.right + pad, r.top + pad });
    InvalidateRectClamped(RECT{ r.left - pad, r.bottom - pad, r.right + pad, r.bottom + pad });
    InvalidateRectClamped(RECT{ r.left - pad, r.top - pad, r.left + pad, r.bottom + pad });
    InvalidateRectClamped(RECT{ r.right - pad, r.top - pad, r.right + pad, r.bottom + pad });
}

void CaptureOverlay::InvalidateActiveRectDiff(const RECT& oldR, const RECT& newR, int pad) {
    if (EqualRect(&oldR, &newR)) return;

    const bool oldValid = IsRectNonEmpty(oldR);
    const bool newValid = IsRectNonEmpty(newR);
    if (!oldValid && !newValid) return;

    if (!oldValid) {
        InvalidateRectClamped(newR, pad);
        return;
    }
    if (!newValid) {
        InvalidateRectClamped(oldR, pad);
        return;
    }

    if (!RectsIntersect(oldR, newR)) {
        InvalidateRectClamped(oldR, pad);
        InvalidateRectClamped(newR, pad);
        return;
    }

    // Invalidate old border + handle strips
    InvalidateBorderStrips(oldR, pad);
    InvalidateBorderStrips(newR, pad);

    // Invalidate symmetric-difference strips (bright <-> dim transitions)
    RECT inter{
        std::max(oldR.left, newR.left),
        std::max(oldR.top, newR.top),
        std::min(oldR.right, newR.right),
        std::min(oldR.bottom, newR.bottom)
    };
    auto invalDiffAgainstInter = [&](const RECT& r) {
        if (r.top < inter.top)       InvalidateRectClamped(RECT{ r.left, r.top, r.right, inter.top }, 2);
        if (r.bottom > inter.bottom) InvalidateRectClamped(RECT{ r.left, inter.bottom, r.right, r.bottom }, 2);
        if (r.left < inter.left)     InvalidateRectClamped(RECT{ r.left, inter.top, inter.left, inter.bottom }, 2);
        if (r.right > inter.right)   InvalidateRectClamped(RECT{ inter.right, inter.top, r.right, inter.bottom }, 2);
    };
    invalDiffAgainstInter(oldR);
    invalDiffAgainstInter(newR);
}

void CaptureOverlay::InvalidateDirtyOverlay(bool forceToolbar) {
    if (!hwnd_) return;

    const RECT curActive = CurrentActiveRect();
    const bool curShowHandles =
        (state_ == State::Selected || state_ == State::Moving || state_ == State::Resizing) && !brushMode_;

    const UINT oldDpi = IsRectNonEmpty(prevActiveRect_)
        ? GetDpiAtLocal(POINT{ prevActiveRect_.left, prevActiveRect_.top })
        : GetDpiAtLocal(cursorLocal_);
    const UINT newDpi = IsRectNonEmpty(curActive)
        ? GetDpiAtLocal(POINT{ curActive.left, curActive.top })
        : GetDpiAtLocal(cursorLocal_);
    const int borderPad = ScalePx(10, std::max(oldDpi, newDpi));

    if (!EqualRect(&prevActiveRect_, &curActive)) {
        InvalidateActiveRectDiff(prevActiveRect_, curActive, borderPad);
    } else if (curShowHandles != prevShowHandles_ && IsRectNonEmpty(curActive)) {
        InvalidateBorderStrips(curActive, borderPad);
    }

    const RECT curBadge = ComputeBadgeRect(curActive);
    const std::wstring curBadgeText = IsRectNonEmpty(curActive) ? FormatBadgeText(curActive) : std::wstring();
    if (!EqualRect(&prevBadgeRect_, &curBadge) || curBadgeText != prevBadgeText_) {
        InvalidateRectClamped(prevBadgeRect_, 4);
        InvalidateRectClamped(curBadge, 4);
    }

    const RECT curMag = ComputeMagnifierRect(cursorLocal_);
    if (!EqualRect(&prevMagRect_, &curMag) || IsRectNonEmpty(curMag)) {
        InvalidateRectClamped(prevMagRect_, 4);
        InvalidateRectClamped(curMag, 4);
    }

    const bool showBar = (state_ == State::Selected || state_ == State::Drawing);
    const RECT curMain = showBar ? mainBarRect_ : RECT{};
    const RECT curSub  = (showBar && brushMode_) ? subBarRect_ : RECT{};
    if (forceToolbar || !EqualRect(&prevMainBarRect_, &curMain)) {
        InvalidateRectClamped(prevMainBarRect_, 4);
        InvalidateRectClamped(curMain, 4);
    }
    if (forceToolbar || !EqualRect(&prevSubBarRect_, &curSub)) {
        InvalidateRectClamped(prevSubBarRect_, 4);
        InvalidateRectClamped(curSub, 4);
    }

    const RECT curBrush = ComputeBrushCursorRect(cursorLocal_);
    if (!EqualRect(&prevBrushCursorRect_, &curBrush)) {
        InvalidateRectClamped(prevBrushCursorRect_, 3);
        InvalidateRectClamped(curBrush, 3);
    }

    // Lock prev* snapshot atomically to the exact regions already unioned into Windows' hrgnUpdate
    // so a partial WM_PAINT can never wipe or desync un-invalidated regions on screen.
    prevActiveRect_      = curActive;
    prevShowHandles_     = curShowHandles;
    prevBadgeRect_       = curBadge;
    prevBadgeText_       = curBadgeText;
    prevMagRect_         = curMag;
    prevMainBarRect_     = curMain;
    prevSubBarRect_      = curSub;
    prevBrushCursorRect_ = curBrush;
}

void CaptureOverlay::InvalidateStrokeCache() {
    strokeCacheDirty_ = true;
}

void CaptureOverlay::DrawStrokeOnGraphics(Gdiplus::Graphics& g, const BrushStroke& s) {
    if (s.points.empty()) return;
    Gdiplus::Color col(255, GetRValue(s.color), GetGValue(s.color), GetBValue(s.color));
    if (s.points.size() == 1) {
        Gdiplus::SolidBrush br(col);
        float r = s.width * 0.5f;
        g.FillEllipse(&br, s.points[0].x - r, s.points[0].y - r, s.width, s.width);
    } else {
        Gdiplus::Pen pen(col, s.width);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);
        std::vector<Gdiplus::PointF> pts;
        pts.reserve(s.points.size());
        for (const auto& p : s.points) {
            pts.emplace_back(static_cast<Gdiplus::REAL>(p.x), static_cast<Gdiplus::REAL>(p.y));
        }
        g.DrawLines(&pen, pts.data(), static_cast<INT>(pts.size()));
    }
}

void CaptureOverlay::EnsureStrokeCacheBuilt() {
    if (strokes_.empty()) {
        strokeCacheBmp_.reset();
        strokeCacheDirty_ = false;
        strokeCacheRect_ = RECT{};
        return;
    }

    int w = selRect_.right - selRect_.left;
    int h = selRect_.bottom - selRect_.top;
    if (w <= 0 || h <= 0) {
        strokeCacheBmp_.reset();
        strokeCacheDirty_ = false;
        return;
    }

    if (!strokeCacheDirty_ && strokeCacheBmp_ && EqualRect(&strokeCacheRect_, &selRect_)) {
        return;
    }

    strokeCacheBmp_ = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
    if (strokeCacheBmp_->GetLastStatus() != Gdiplus::Ok) {
        strokeCacheBmp_.reset();
        return;
    }
    strokeCacheRect_ = selRect_;

    Gdiplus::Graphics g(strokeCacheBmp_.get());
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.TranslateTransform(static_cast<Gdiplus::REAL>(-selRect_.left), static_cast<Gdiplus::REAL>(-selRect_.top));

    for (const auto& s : strokes_) {
        DrawStrokeOnGraphics(g, s);
    }
    strokeCacheDirty_ = false;
}

void CaptureOverlay::RasterizeStrokeToCache(const BrushStroke& stroke) {
    int w = selRect_.right - selRect_.left;
    int h = selRect_.bottom - selRect_.top;
    if (w <= 0 || h <= 0) return;

    if (strokeCacheDirty_ || !strokeCacheBmp_ || !EqualRect(&strokeCacheRect_, &selRect_)) {
        EnsureStrokeCacheBuilt();
        return;
    }

    Gdiplus::Graphics g(strokeCacheBmp_.get());
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.TranslateTransform(static_cast<Gdiplus::REAL>(-selRect_.left), static_cast<Gdiplus::REAL>(-selRect_.top));
    DrawStrokeOnGraphics(g, stroke);
}

void CaptureOverlay::UpdateToolbarLayout() {
    toolButtons_.clear();
    mainBarRect_ = RECT{};
    subBarRect_ = RECT{};

    if (selRect_.right <= selRect_.left || selRect_.bottom <= selRect_.top) return;

    // BUG-10: Use bottom - 1 because monitor rectangles are half-open [top, bottom)
    POINT anchorPt{ (selRect_.left + selRect_.right) / 2, std::max<LONG>(selRect_.top, selRect_.bottom - 1) };
    UINT dpi = GetDpiAtLocal(anchorPt);
    RECT mon = GetMonitorRectLocal(anchorPt);

    const int padX   = ScalePx(8, dpi);
    const int padY   = ScalePx(6, dpi);
    const int btnW   = ScalePx(34, dpi);
    const int btnH   = ScalePx(30, dpi);
    const int okBtnW = ScalePx(mode_ == OverlayMode::RecordSelect ? 76 : 54, dpi);
    const int gap    = ScalePx(4, dpi);
    const int sepW   = ScalePx(9, dpi);
    const int margin = ScalePx(8, dpi);

    int mainW = (mode_ == OverlayMode::RecordSelect)
        ? (padX * 2 + btnW + gap + okBtnW)
        : (padX * 2 + btnW + gap + btnW + sepW + btnW + gap + okBtnW);
    int mainH = padY * 2 + btnH;

    const int subBtn  = ScalePx(24, dpi);
    const int subGap  = ScalePx(5, dpi);
    const int subPadX = ScalePx(10, dpi);
    const int subPadY = ScalePx(6, dpi);
    int subW = subPadX * 2 + subBtn * 3 + subGap * 2 + sepW + subBtn * 6 + subGap * 5;
    int subH = subPadY * 2 + subBtn;

    bool showSub = (mode_ == OverlayMode::Screenshot && brushMode_);
    int totalNeededH = mainH + (showSub ? (ScalePx(6, dpi) + subH) : 0);

    int barX = selRect_.right - mainW;
    if (barX < mon.left + margin) barX = mon.left + margin;
    if (barX + mainW > mon.right - margin) barX = mon.right - margin - mainW;

    int barY = selRect_.bottom + margin;
    bool subBelow = true;
    if (barY + totalNeededH > mon.bottom - margin) {
        int aboveY = selRect_.top - margin - mainH;
        if (aboveY - (showSub ? (ScalePx(6, dpi) + subH) : 0) >= mon.top + margin) {
            barY = aboveY;
            subBelow = false;
        } else {
            barY = selRect_.bottom - margin - totalNeededH;
            if (barY < mon.top + margin) barY = mon.top + margin;
            subBelow = true;
        }
    }

    mainBarRect_ = RECT{ barX, barY, barX + mainW, barY + mainH };

    int cx = barX + padX;
    int cy = barY + padY;
    if (mode_ == OverlayMode::RecordSelect) {
        toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::Cancel, 0, 0 });
        cx += btnW + gap;
        toolButtons_.push_back({ RECT{ cx, cy, cx + okBtnW, cy + btnH }, ToolAction::Confirm, 0, 0 });
    } else {
        toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::BrushToggle, 0, 0 });
        cx += btnW + gap;
        toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::Undo, 0, 0 });
        cx += btnW + sepW;
        toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::Cancel, 0, 0 });
        cx += btnW + gap;
        toolButtons_.push_back({ RECT{ cx, cy, cx + okBtnW, cy + btnH }, ToolAction::Confirm, 0, 0 });
    }

    if (showSub) {
        int subX = mainBarRect_.right - subW;
        if (subX < mon.left + margin) subX = mon.left + margin;
        if (subX + subW > mon.right - margin) subX = mon.right - margin - subW;

        int subY = subBelow ? (mainBarRect_.bottom + ScalePx(6, dpi))
                            : (mainBarRect_.top - ScalePx(6, dpi) - subH);
        subBarRect_ = RECT{ subX, subY, subX + subW, subY + subH };

        int sx = subX + subPadX;
        int sy = subY + subPadY;
        const ToolAction sizeActs[3] = { ToolAction::Size0, ToolAction::Size1, ToolAction::Size2 };
        for (int i = 0; i < 3; ++i) {
            toolButtons_.push_back({ RECT{ sx, sy, sx + subBtn, sy + subBtn }, sizeActs[i], 0, i });
            sx += subBtn + (i < 2 ? subGap : 0);
        }
        sx += sepW;
        const ToolAction colActs[6] = {
            ToolAction::Color0, ToolAction::Color1, ToolAction::Color2,
            ToolAction::Color3, ToolAction::Color4, ToolAction::Color5
        };
        for (int i = 0; i < 6; ++i) {
            toolButtons_.push_back({ RECT{ sx, sy, sx + subBtn, sy + subBtn }, colActs[i], kPaletteColors[i], 0 });
            sx += subBtn + (i < 5 ? subGap : 0);
        }
    }
}

CaptureOverlay::HitZone CaptureOverlay::HitTest(POINT pt, ToolAction* outAction) const {
    if (outAction) *outAction = ToolAction::None;
    if (state_ != State::Selected && state_ != State::Drawing) return HitZone::None;

    for (const auto& tb : toolButtons_) {
        if (PointInRectInclusive(pt, tb.rect)) {
            if (outAction) *outAction = tb.action;
            return HitZone::ToolbarBtn;
        }
    }
    if (PointInRectInclusive(pt, mainBarRect_) || (brushMode_ && PointInRectInclusive(pt, subBarRect_))) {
        return HitZone::ToolbarBtn;
    }

    if (brushMode_) {
        return PointInRectInclusive(pt, selRect_) ? HitZone::InsideSel : HitZone::None;
    }

    UINT dpi = GetDpiAtLocal(pt);
    int hr = ScalePx(7, dpi);
    int mx = (selRect_.left + selRect_.right) / 2;
    int my = (selRect_.top + selRect_.bottom) / 2;

    auto nearPt = [&](int hx, int hy) {
        return std::abs(pt.x - hx) <= hr && std::abs(pt.y - hy) <= hr;
    };

    if (nearPt(selRect_.left, selRect_.top))     return HitZone::HandleNW;
    if (nearPt(selRect_.right, selRect_.top))    return HitZone::HandleNE;
    if (nearPt(selRect_.left, selRect_.bottom))  return HitZone::HandleSW;
    if (nearPt(selRect_.right, selRect_.bottom)) return HitZone::HandleSE;
    if (nearPt(mx, selRect_.top))                return HitZone::HandleN;
    if (nearPt(mx, selRect_.bottom))             return HitZone::HandleS;
    if (nearPt(selRect_.left, my))               return HitZone::HandleW;
    if (nearPt(selRect_.right, my))              return HitZone::HandleE;

    int edgeTol = ScalePx(4, dpi);
    if (pt.x >= selRect_.left - edgeTol && pt.x <= selRect_.right + edgeTol) {
        if (std::abs(pt.y - selRect_.top) <= edgeTol) return HitZone::HandleN;
        if (std::abs(pt.y - selRect_.bottom) <= edgeTol) return HitZone::HandleS;
    }
    if (pt.y >= selRect_.top - edgeTol && pt.y <= selRect_.bottom + edgeTol) {
        if (std::abs(pt.x - selRect_.left) <= edgeTol) return HitZone::HandleW;
        if (std::abs(pt.x - selRect_.right) <= edgeTol) return HitZone::HandleE;
    }

    if (PointInRectInclusive(pt, selRect_)) {
        return HitZone::InsideSel;
    }
    return HitZone::None;
}

void CaptureOverlay::HandleToolAction(ToolAction action) {
    switch (action) {
        case ToolAction::BrushToggle:
            brushMode_ = !brushMode_;
            UpdateToolbarLayout();
            InvalidateDirtyOverlay(true);
            break;
        case ToolAction::Undo:
            if (!strokes_.empty()) {
                strokes_.pop_back();
                InvalidateStrokeCache();
                InvalidateRectClamped(selRect_, 4);
                InvalidateDirtyOverlay(true);
            }
            break;
        case ToolAction::Cancel:
            Cancel();
            break;
        case ToolAction::Confirm:
            ConfirmAndExport();
            break;
        case ToolAction::Size0: brushSizeIndex_ = 0; InvalidateDirtyOverlay(true); break;
        case ToolAction::Size1: brushSizeIndex_ = 1; InvalidateDirtyOverlay(true); break;
        case ToolAction::Size2: brushSizeIndex_ = 2; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color0: brushColor_ = kPaletteColors[0]; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color1: brushColor_ = kPaletteColors[1]; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color2: brushColor_ = kPaletteColors[2]; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color3: brushColor_ = kPaletteColors[3]; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color4: brushColor_ = kPaletteColors[4]; InvalidateDirtyOverlay(true); break;
        case ToolAction::Color5: brushColor_ = kPaletteColors[5]; InvalidateDirtyOverlay(true); break;
        default:
            break;
    }
}

void CaptureOverlay::OnLButtonDown(POINT pt) {
    cursorLocal_ = pt;

    if (state_ == State::Hovering) {
        dragStart_ = pt;
        recordDragMonitorBounds_ = GetMonitorRectLocal(pt);
        movedEnoughForDrag_ = false;
        state_ = State::DraggingNew;
        SetCapture(hwnd_);
        InvalidateDirtyOverlay(false);
        return;
    }

    if (state_ == State::Selected) {
        ToolAction act = ToolAction::None;
        HitZone hz = HitTest(pt, &act);
        if (hz == HitZone::ToolbarBtn) {
            if (act != ToolAction::None) {
                HandleToolAction(act);
            }
            return;
        }
        if (brushMode_) {
            if (hz == HitZone::InsideSel) {
                UINT dpi = GetDpiAtLocal(pt);
                currentStroke_.points.clear();
                currentStroke_.points.push_back(pt);
                currentStroke_.color = brushColor_;
                currentStroke_.width = CurrentBrushWidthPx(dpi);
                state_ = State::Drawing;
                SetCapture(hwnd_);
                int pad = static_cast<int>(std::ceil(currentStroke_.width)) + 4;
                InvalidateRectClamped(RECT{ pt.x - pad, pt.y - pad, pt.x + pad, pt.y + pad });
                InvalidateDirtyOverlay(false);
            }
            return;
        }

        if (hz == HitZone::InsideSel) {
            dragStart_ = pt;
            dragOrigSel_ = selRect_;
            recordDragMonitorBounds_ = GetMonitorRectLocal(POINT{ (selRect_.left + selRect_.right) / 2, (selRect_.top + selRect_.bottom) / 2 });
            selectedRecordHwnd_ = nullptr; // Moving box turns selection into custom region recording
            state_ = State::Moving;
            SetCapture(hwnd_);
            InvalidateDirtyOverlay(true); // hide toolbar during move
            return;
        }

        if (hz >= HitZone::HandleNW && hz <= HitZone::HandleSE) {
            dragStart_ = pt;
            dragOrigSel_ = selRect_;
            recordDragMonitorBounds_ = GetMonitorRectLocal(POINT{ (selRect_.left + selRect_.right) / 2, (selRect_.top + selRect_.bottom) / 2 });
            selectedRecordHwnd_ = nullptr; // Resizing box turns selection into custom region recording
            activeResizeZone_ = hz;
            state_ = State::Resizing;
            SetCapture(hwnd_);
            InvalidateDirtyOverlay(true); // hide toolbar & show magnifier during resize
            return;
        }
    }
}

void CaptureOverlay::OnMouseMove(POINT pt) {
    cursorLocal_ = pt;

    switch (state_) {
        case State::Hovering:
            UpdateHoverTarget(pt, true, true);
            InvalidateDirtyOverlay(false);
            break;

        case State::DraggingNew: {
            int dx = std::abs(pt.x - dragStart_.x);
            int dy = std::abs(pt.y - dragStart_.y);
            if (!movedEnoughForDrag_ && (dx >= 4 || dy >= 4)) {
                movedEnoughForDrag_ = true;
            }
            if (movedEnoughForDrag_) {
                selectedRecordHwnd_ = nullptr;
                selRect_ = (mode_ == OverlayMode::RecordSelect)
                    ? NormalizeClampedToRect(dragStart_, pt, recordDragMonitorBounds_)
                    : NormalizeClamped(dragStart_, pt);
            }
            InvalidateDirtyOverlay(false);
            break;
        }

        case State::Moving: {
            int dx = pt.x - dragStart_.x;
            int dy = pt.y - dragStart_.y;
            int w = dragOrigSel_.right - dragOrigSel_.left;
            int h = dragOrigSel_.bottom - dragOrigSel_.top;
            RECT bounds = (mode_ == OverlayMode::RecordSelect)
                ? recordDragMonitorBounds_
                : RECT{ 0, 0, screen_.width, screen_.height };
            if (mode_ == OverlayMode::RecordSelect) {
                w = std::min<int>(w, bounds.right - bounds.left);
                h = std::min<int>(h, bounds.bottom - bounds.top);
            }
            int maxX = std::max<int>(bounds.left, bounds.right - w);
            int maxY = std::max<int>(bounds.top, bounds.bottom - h);
            int nx = std::clamp<int>(dragOrigSel_.left + dx, bounds.left, maxX);
            int ny = std::clamp<int>(dragOrigSel_.top + dy, bounds.top, maxY);
            selRect_ = RECT{ nx, ny, nx + w, ny + h };
            if (!strokes_.empty()) InvalidateStrokeCache();
            InvalidateDirtyOverlay(false);
            break;
        }

        case State::Resizing: {
            int dx = pt.x - dragStart_.x;
            int dy = pt.y - dragStart_.y;
            int l = dragOrigSel_.left;
            int t = dragOrigSel_.top;
            int r = dragOrigSel_.right;
            int b = dragOrigSel_.bottom;

            switch (activeResizeZone_) {
                case HitZone::HandleNW: l += dx; t += dy; break;
                case HitZone::HandleN:  t += dy; break;
                case HitZone::HandleNE: r += dx; t += dy; break;
                case HitZone::HandleW:  l += dx; break;
                case HitZone::HandleE:  r += dx; break;
                case HitZone::HandleSW: l += dx; b += dy; break;
                case HitZone::HandleS:  b += dy; break;
                case HitZone::HandleSE: r += dx; b += dy; break;
                default: break;
            }
            RECT bounds = (mode_ == OverlayMode::RecordSelect)
                ? recordDragMonitorBounds_
                : RECT{ 0, 0, screen_.width, screen_.height };
            selRect_ = NormalizeClampedToRect(POINT{ l, t }, POINT{ r, b }, bounds);
            int minSz = (mode_ == OverlayMode::RecordSelect) ? 64 : 2;
            if (selRect_.right - selRect_.left < minSz) {
                selRect_.right = std::min<LONG>(selRect_.left + minSz, bounds.right);
                if (selRect_.right - selRect_.left < minSz) {
                    selRect_.left = std::max<LONG>(bounds.left, selRect_.right - minSz);
                }
            }
            if (selRect_.bottom - selRect_.top < minSz) {
                selRect_.bottom = std::min<LONG>(selRect_.top + minSz, bounds.bottom);
                if (selRect_.bottom - selRect_.top < minSz) {
                    selRect_.top = std::max<LONG>(bounds.top, selRect_.bottom - minSz);
                }
            }
            if (!strokes_.empty()) InvalidateStrokeCache();
            InvalidateDirtyOverlay(false);
            break;
        }

        case State::Drawing: {
            POINT clamped{
                std::clamp(pt.x, selRect_.left, selRect_.right),
                std::clamp(pt.y, selRect_.top, selRect_.bottom)
            };
            // P7: Distance-threshold point decimation (~1.5dp) reduces stroke vertex count cleanly
            UINT dpi = GetDpiAtLocal(clamped);
            float minDist = std::max(1.5f, ScaleF(1.5f, dpi));
            int minDistSq = static_cast<int>(minDist * minDist);

            if (currentStroke_.points.empty()) {
                currentStroke_.points.push_back(clamped);
                int pad = static_cast<int>(std::ceil(currentStroke_.width)) + 4;
                InvalidateRectClamped(RECT{ clamped.x - pad, clamped.y - pad, clamped.x + pad, clamped.y + pad });
            } else {
                POINT prev = currentStroke_.points.back();
                int dx = clamped.x - prev.x;
                int dy = clamped.y - prev.y;
                if (dx * dx + dy * dy >= minDistSq) {
                    currentStroke_.points.push_back(clamped);
                    int pad = static_cast<int>(std::ceil(currentStroke_.width)) + 4;
                    RECT segRect{
                        std::min(prev.x, clamped.x) - pad,
                        std::min(prev.y, clamped.y) - pad,
                        std::max(prev.x, clamped.x) + pad,
                        std::max(prev.y, clamped.y) + pad
                    };
                    InvalidateRectClamped(segRect);
                }
            }
            InvalidateDirtyOverlay(false);
            break;
        }

        case State::Selected: {
            ToolAction act = ToolAction::None;
            HitTest(pt, &act);
            bool hoverChanged = (act != hoverAction_);
            if (hoverChanged) {
                hoverAction_ = act;
            }
            InvalidateDirtyOverlay(hoverChanged);
            break;
        }
    }

    UpdateCursor(pt);
}

void CaptureOverlay::OnLButtonUp(POINT pt) {
    cursorLocal_ = pt;

    if (state_ == State::DraggingNew) {
        // B11: Update state BEFORE ReleaseCapture() so synchronous WM_CAPTURECHANGED never double-runs
        if (!movedEnoughForDrag_) {
            selRect_ = hoverRect_;
            selectedRecordHwnd_ = (mode_ == OverlayMode::RecordSelect)
                ? detector_.GetWindowHwnd(hoverWindowId_)
                : nullptr;
        } else {
            selectedRecordHwnd_ = nullptr;
            selRect_ = (mode_ == OverlayMode::RecordSelect)
                ? NormalizeClampedToRect(dragStart_, pt, recordDragMonitorBounds_)
                : NormalizeClamped(dragStart_, pt);
        }

        int minSel = (mode_ == OverlayMode::RecordSelect) ? 64 : 2;
        if (selRect_.right - selRect_.left >= minSel && selRect_.bottom - selRect_.top >= minSel) {
            state_ = State::Selected;
            UpdateToolbarLayout();
        } else {
            selectedRecordHwnd_ = nullptr;
            state_ = State::Hovering;
            UpdateHoverTarget(pt, true, mode_ == OverlayMode::Screenshot);
        }

        if (GetCapture() == hwnd_) {
            releasingCapture_ = true;
            ReleaseCapture();
            releasingCapture_ = false;
        }
        // Repaint selection handles + hide magnifier + show toolbar
        InvalidateRectClamped(selRect_, ScalePx(10, GetDpiAtLocal(POINT{ selRect_.left, selRect_.top })));
        InvalidateDirtyOverlay(true);
        return;
    }

    if (state_ == State::Moving || state_ == State::Resizing) {
        state_ = State::Selected;
        UpdateToolbarLayout();
        if (GetCapture() == hwnd_) {
            releasingCapture_ = true;
            ReleaseCapture();
            releasingCapture_ = false;
        }
        InvalidateDirtyOverlay(true);
        return;
    }

    if (state_ == State::Drawing) {
        state_ = State::Selected;
        if (!currentStroke_.points.empty()) {
            strokes_.push_back(std::move(currentStroke_));
            currentStroke_.points.clear();
            RasterizeStrokeToCache(strokes_.back());
        }
        if (GetCapture() == hwnd_) {
            releasingCapture_ = true;
            ReleaseCapture();
            releasingCapture_ = false;
        }
        // Enable Undo button highlight on main bar
        InvalidateDirtyOverlay(true);
        return;
    }
}

void CaptureOverlay::OnLButtonDblClk(POINT pt) {
    // B2: Only confirm when double-clicking inside selection with brush OFF;
    // ALL other rapid second clicks (Undo, color/size switches, brush dots, handles) forward to OnLButtonDown!
    if (state_ == State::Selected && !brushMode_) {
        ToolAction act = ToolAction::None;
        HitZone hz = HitTest(pt, &act);
        if (hz == HitZone::InsideSel) {
            ConfirmAndExport();
            return;
        }
    }
    OnLButtonDown(pt);
}

void CaptureOverlay::OnRButtonUp(POINT pt) {
    cursorLocal_ = pt;
    if (state_ == State::Hovering) {
        Cancel();
        return;
    }
    if (state_ == State::Selected) {
        if (brushMode_) {
            brushMode_ = false;
            UpdateToolbarLayout();
            InvalidateRectClamped(selRect_, ScalePx(10, GetDpiAtLocal(POINT{ selRect_.left, selRect_.top })));
            InvalidateDirtyOverlay(true);
        } else {
            RECT oldSel = selRect_;
            selectedRecordHwnd_ = nullptr;
            strokes_.clear();
            InvalidateStrokeCache();
            selRect_ = RECT{};
            toolButtons_.clear();
            mainBarRect_ = RECT{};
            subBarRect_ = RECT{};
            state_ = State::Hovering;
            hoverManualOverride_ = false;
            UpdateHoverTarget(pt, true, true);
            InvalidateRectClamped(oldSel, ScalePx(10, GetDpiAtLocal(pt)));
            InvalidateDirtyOverlay(true);
        }
    }
}

void CaptureOverlay::UpdateHoverTarget(POINT pt, bool resetLevelIfWindowChanged, bool requestUia) {
    RECT prevManualRect = hoverRect_;
    bool topOnly = (mode_ == OverlayMode::RecordSelect);
    auto hit = detector_.HitTestHierarchyLocal(pt, topOnly);
    hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));

    if (hoverManualOverride_) {
        int moveDist = std::abs(pt.x - hoverOverrideAnchor_.x) + std::abs(pt.y - hoverOverrideAnchor_.y);
        if (topOnly || (resetLevelIfWindowChanged && hit.windowId != hoverWindowId_) || moveDist > 24) {
            hoverManualOverride_ = false;
        }
    }

    hoverWindowId_ = hit.windowId;
    if (!hoverManualOverride_) {
        hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
    } else {
        int matchedIdx = -1;
        for (int i = 0; i < static_cast<int>(hit.rects.size()); ++i) {
            if (NearSameRect(hit.rects[static_cast<size_t>(i)], prevManualRect)) {
                matchedIdx = i;
                break;
            }
        }
        hoverLevel_ = (matchedIdx >= 0) ? matchedIdx : std::clamp(hoverLevel_, 0, hoverLevelCount_ - 1);
    }
    hoverRect_ = hit.rects.empty() ? RECT{ 0, 0, screen_.width, screen_.height }
                                   : hit.rects[static_cast<size_t>(std::clamp(hoverLevel_, 0, static_cast<int>(hit.rects.size()) - 1))];

    if (!topOnly && requestUia && cfg_.deepComponentDetect && hit.windowId >= 0) {
        HWND targetHwnd = nullptr;
        RECT winScreenRect{};
        if (detector_.GetWindowForUia(hit.windowId, targetHwnd, winScreenRect)) {
            POINT screenPt{ pt.x + screen_.originX, pt.y + screen_.originY };
            uiaScanner_.RequestScanAt(hit.windowId, targetHwnd, winScreenRect, screenPt, GetDpiAtLocal(pt));
        }
    }
}

void CaptureOverlay::OnUiaResultsReady() {
    auto items = uiaScanner_.TakeResults();
    bool changed = false;
    for (const auto& item : items) {
        if (detector_.MergeUiaRects(item.windowId, item.localRects)) {
            changed = true;
        }
    }
    if (changed && state_ == State::Hovering && hwnd_) {
        UpdateHoverTarget(cursorLocal_, false, false);
        InvalidateDirtyOverlay(false);
    }
}

void CaptureOverlay::OnMouseWheel(int delta) {
    if (state_ != State::Hovering || mode_ == OverlayMode::RecordSelect) return;
    auto hit = detector_.HitTestHierarchyLocal(cursorLocal_);
    hoverWindowId_ = hit.windowId;
    hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));
    if (hoverLevelCount_ <= 1 || hit.rects.empty()) return;

    if (!hoverManualOverride_) {
        hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
    } else {
        hoverLevel_ = std::clamp(hoverLevel_, 0, hoverLevelCount_ - 1);
    }

    if (delta < 0) {
        if (hoverLevel_ + 1 < hoverLevelCount_) ++hoverLevel_;
    } else if (delta > 0) {
        if (hoverLevel_ > 0) --hoverLevel_;
    }
    hoverLevel_ = std::clamp(hoverLevel_, 0, static_cast<int>(hit.rects.size()) - 1);
    hoverManualOverride_ = true;
    hoverOverrideAnchor_ = cursorLocal_;
    hoverRect_ = hit.rects[static_cast<size_t>(hoverLevel_)];
    InvalidateDirtyOverlay(false);
}

void CaptureOverlay::OnKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE) {
        Cancel();
        return;
    }
    if (vk == VK_TAB && state_ == State::Hovering && mode_ == OverlayMode::Screenshot) {
        auto hit = detector_.HitTestHierarchyLocal(cursorLocal_);
        hoverWindowId_ = hit.windowId;
        hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));
        if (hoverLevelCount_ > 1 && !hit.rects.empty()) {
            if (!hoverManualOverride_) {
                hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
            } else {
                hoverLevel_ = std::clamp(hoverLevel_, 0, hoverLevelCount_ - 1);
            }
            hoverLevel_ = (hoverLevel_ + 1) % hoverLevelCount_;
            hoverManualOverride_ = true;
            hoverOverrideAnchor_ = cursorLocal_;
            hoverRect_ = hit.rects[static_cast<size_t>(hoverLevel_)];
            InvalidateDirtyOverlay(false);
        }
        return;
    }
    if (vk == VK_RETURN && state_ == State::Selected) {
        ConfirmAndExport();
        return;
    }
    if (vk == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) && mode_ == OverlayMode::Screenshot) {
        if (state_ == State::Drawing) {
            currentStroke_.points.clear();
            state_ = State::Selected;
            if (GetCapture() == hwnd_) {
                releasingCapture_ = true;
                ReleaseCapture();
                releasingCapture_ = false;
            }
            InvalidateRectClamped(selRect_, 4);
            InvalidateDirtyOverlay(true);
        } else if (!strokes_.empty()) {
            strokes_.pop_back();
            InvalidateStrokeCache();
            InvalidateRectClamped(selRect_, 4);
            InvalidateDirtyOverlay(true);
        }
        return;
    }
    if (vk == 'B' && state_ == State::Selected && mode_ == OverlayMode::Screenshot) {
        HandleToolAction(ToolAction::BrushToggle);
        return;
    }
    if (vk == 'C' && (state_ == State::Hovering || state_ == State::DraggingNew || state_ == State::Resizing)) {
        int px = std::clamp<int>(cursorLocal_.x, 0, screen_.width - 1);
        int py = std::clamp<int>(cursorLocal_.y, 0, screen_.height - 1);
        const uint8_t* p = screen_.pixels + (static_cast<size_t>(py) * screen_.width + px) * 4;
        wchar_t hex[32]{};
        swprintf_s(hex, L"#%02X%02X%02X", p[2], p[1], p[0]);
        CopyTextToClipboard(hwnd_, hex);
        flashText_ = std::wstring(L"已复制 ") + hex;
        flashUntilTick_ = GetTickCount() + 1200;
        SetTimer(hwnd_, kTimerFlashExpire, 1250, nullptr);
        InvalidateRectClamped(ComputeMagnifierRect(cursorLocal_), 4);
        InvalidateDirtyOverlay(false);
        return;
    }
}

void CaptureOverlay::UpdateCursor(POINT pt) {
    LPCWSTR cursorId = IDC_CROSS;
    if (state_ == State::Selected) {
        ToolAction act = ToolAction::None;
        HitZone hz = HitTest(pt, &act);
        switch (hz) {
            case HitZone::ToolbarBtn: cursorId = IDC_HAND; break;
            case HitZone::HandleNW:
            case HitZone::HandleSE:   cursorId = IDC_SIZENWSE; break;
            case HitZone::HandleNE:
            case HitZone::HandleSW:   cursorId = IDC_SIZENESW; break;
            case HitZone::HandleN:
            case HitZone::HandleS:    cursorId = IDC_SIZENS; break;
            case HitZone::HandleW:
            case HitZone::HandleE:    cursorId = IDC_SIZEWE; break;
            case HitZone::InsideSel:  cursorId = brushMode_ ? IDC_CROSS : IDC_SIZEALL; break;
            default:                  cursorId = IDC_ARROW; break;
        }
    } else if (state_ == State::Moving) {
        cursorId = IDC_SIZEALL;
    } else if (state_ == State::Drawing) {
        cursorId = IDC_CROSS;
    }
    SetCursor(LoadCursorW(nullptr, cursorId));
}

void CaptureOverlay::FillBackbufferDirty(const RECT& dirty, const RECT& activeRect) {
    const int w = screen_.width;
    const uint32_t* srcBase = reinterpret_cast<const uint32_t*>(screen_.pixels);
    uint32_t* dstBase = backPixels_;

    RECT bright{
        std::max(dirty.left, activeRect.left),
        std::max(dirty.top, activeRect.top),
        std::min(dirty.right, activeRect.right),
        std::min(dirty.bottom, activeRect.bottom)
    };
    const bool hasBright = IsRectNonEmpty(bright);
    const int dirtyW = dirty.right - dirty.left;

    for (int y = dirty.top; y < dirty.bottom; ++y) {
        const uint32_t* srcRow = srcBase + static_cast<size_t>(y) * w;
        uint32_t* dstRow = dstBase + static_cast<size_t>(y) * w;

        if (hasBright && y >= bright.top && y < bright.bottom) {
            if (bright.left > dirty.left) {
                DimSpan32(dstRow + dirty.left, srcRow + dirty.left, bright.left - dirty.left);
            }
            int bw = bright.right - bright.left;
            std::memcpy(dstRow + bright.left, srcRow + bright.left, static_cast<size_t>(bw) * 4);
            if (dirty.right > bright.right) {
                DimSpan32(dstRow + bright.right, srcRow + bright.right, dirty.right - bright.right);
            }
        } else {
            DimSpan32(dstRow + dirty.left, srcRow + dirty.left, dirtyW);
        }
    }
}

void CaptureOverlay::PaintStrokes(Gdiplus::Graphics& g, const RECT& activeRect, const RECT& dirty) {
    if (strokes_.empty() && currentStroke_.points.empty()) return;
    if (!RectsIntersect(activeRect, dirty)) return;

    Gdiplus::GraphicsState saved = g.Save();
    g.IntersectClip(Gdiplus::Rect(activeRect.left, activeRect.top,
                                  activeRect.right - activeRect.left,
                                  activeRect.bottom - activeRect.top));

    if (!strokes_.empty()) {
        EnsureStrokeCacheBuilt();
        if (strokeCacheBmp_ && EqualRect(&strokeCacheRect_, &activeRect)) {
            RECT slice{
                std::max(dirty.left, activeRect.left),
                std::max(dirty.top, activeRect.top),
                std::min(dirty.right, activeRect.right),
                std::min(dirty.bottom, activeRect.bottom)
            };
            if (IsRectNonEmpty(slice)) {
                int sx = slice.left - activeRect.left;
                int sy = slice.top - activeRect.top;
                int sw = slice.right - slice.left;
                int sh = slice.bottom - slice.top;
                g.DrawImage(strokeCacheBmp_.get(),
                            Gdiplus::Rect(slice.left, slice.top, sw, sh),
                            sx, sy, sw, sh, Gdiplus::UnitPixel);
            }
        } else {
            for (const auto& s : strokes_) DrawStrokeOnGraphics(g, s);
        }
    }

    if (!currentStroke_.points.empty()) {
        DrawStrokeOnGraphics(g, currentStroke_);
    }
    g.Restore(saved);
}

void CaptureOverlay::PaintSelectionChrome(Gdiplus::Graphics& g, const RECT& r, bool showHandles, UINT dpi) {
    float bw = std::max(2.0f, ScaleF(1.6f, dpi));
    Gdiplus::Color accent = (mode_ == OverlayMode::RecordSelect)
        ? Gdiplus::Color(255, 232, 56, 48)
        : Gdiplus::Color(255, 7, 193, 96);
    Gdiplus::Pen borderPen(accent, bw);
    g.DrawRectangle(&borderPen,
                    static_cast<float>(r.left) + bw * 0.5f,
                    static_cast<float>(r.top) + bw * 0.5f,
                    std::max(1.0f, static_cast<float>(r.right - r.left) - bw),
                    std::max(1.0f, static_cast<float>(r.bottom - r.top) - bw));

    if (!showHandles || brushMode_) return;

    float hr = ScaleF(3.6f, dpi);
    float mx = (r.left + r.right) * 0.5f;
    float my = (r.top + r.bottom) * 0.5f;
    const Gdiplus::PointF handles[8] = {
        { static_cast<float>(r.left),  static_cast<float>(r.top) },
        { mx,                          static_cast<float>(r.top) },
        { static_cast<float>(r.right), static_cast<float>(r.top) },
        { static_cast<float>(r.left),  my },
        { static_cast<float>(r.right), my },
        { static_cast<float>(r.left),  static_cast<float>(r.bottom) },
        { mx,                          static_cast<float>(r.bottom) },
        { static_cast<float>(r.right), static_cast<float>(r.bottom) }
    };

    Gdiplus::SolidBrush fillWhite(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::Pen ringPen(accent, std::max(1.5f, ScaleF(1.4f, dpi)));
    for (const auto& hp : handles) {
        g.FillEllipse(&fillWhite, hp.X - hr, hp.Y - hr, hr * 2.0f, hr * 2.0f);
        g.DrawEllipse(&ringPen, hp.X - hr, hp.Y - hr, hr * 2.0f, hr * 2.0f);
    }
}

void CaptureOverlay::PaintDimensionBadge(Gdiplus::Graphics& g, const RECT& r, const RECT& badgeRect, UINT dpi) {
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    if (w <= 0 || h <= 0 || !IsRectNonEmpty(badgeRect)) return;

    std::wstring text = FormatBadgeText(r);
    const auto& fonts = GetFontsForDpi(dpi);

    float padX = ScaleF(8.0f, dpi);
    float padY = ScaleF(4.0f, dpi);
    float bx = static_cast<float>(badgeRect.left);
    float by = static_cast<float>(badgeRect.top);
    float bw = std::max(1.0f, static_cast<float>(badgeRect.right - badgeRect.left - 1));
    float bh = std::max(1.0f, static_cast<float>(badgeRect.bottom - badgeRect.top - 1));

    Gdiplus::SolidBrush bg(Gdiplus::Color(218, 22, 24, 28));
    Gdiplus::Pen border(Gdiplus::Color(70, 255, 255, 255), 1.0f);
    float rad = ScaleF(4.0f, dpi);
    FillRoundedRect(g, bg, bx, by, bw, bh, rad);
    DrawRoundedRect(g, border, bx, by, bw, bh, rad);

    Gdiplus::SolidBrush fg(Gdiplus::Color(255, 245, 247, 250));
    g.DrawString(text.c_str(), -1, fonts.badgeFont.get(), Gdiplus::PointF(bx + padX, by + padY), &fg);
}

void CaptureOverlay::PaintMagnifier(Gdiplus::Graphics& g, POINT pt, const RECT& magRect, const RECT& dirtyClip, UINT dpi) {
    constexpr int sampleW = 21;
    constexpr int sampleH = 15;
    const int zoom   = std::max(6, ScalePx(8, dpi));
    const int viewW  = sampleW * zoom;
    const int viewH  = sampleH * zoom;
    const int totalW = magRect.right - magRect.left;
    const int totalH = magRect.bottom - magRect.top;
    const int mx     = magRect.left;
    const int my     = magRect.top;

    Gdiplus::SolidBrush cardBg(Gdiplus::Color(242, 24, 26, 30));
    g.FillRectangle(&cardBg, mx, my, totalW, totalH);

    int srcX = pt.x - sampleW / 2;
    int srcY = pt.y - sampleH / 2;
    int validL = std::max(0, srcX);
    int validT = std::max(0, srcY);
    int validR = std::min(screen_.width, srcX + sampleW);
    int validB = std::min(screen_.height, srcY + sampleH);
    if (validR > validL && validB > validT) {
        HDC gdc = g.GetHDC();
        if (gdc) {
            int savedDc = SaveDC(gdc);
            IntersectClipRect(gdc, dirtyClip.left, dirtyClip.top, dirtyClip.right, dirtyClip.bottom);
            int oldStretch = SetStretchBltMode(gdc, COLORONCOLOR);
            int dstX = mx + (validL - srcX) * zoom;
            int dstY = my + (validT - srcY) * zoom;
            StretchBlt(gdc, dstX, dstY, (validR - validL) * zoom, (validB - validT) * zoom,
                       origDC_, validL, validT, validR - validL, validB - validT, SRCCOPY);
            SetStretchBltMode(gdc, oldStretch);
            RestoreDC(gdc, savedDc);
            g.ReleaseHDC(gdc);
        }
    }

    int cx = mx + (sampleW / 2) * zoom;
    int cy = my + (sampleH / 2) * zoom;
    Gdiplus::SolidBrush crossBand(Gdiplus::Color(115, 7, 193, 96));
    g.FillRectangle(&crossBand, mx, cy, cx - mx, zoom);
    g.FillRectangle(&crossBand, cx + zoom, cy, mx + viewW - (cx + zoom), zoom);
    g.FillRectangle(&crossBand, cx, my, zoom, cy - my);
    g.FillRectangle(&crossBand, cx, cy + zoom, zoom, my + viewH - (cy + zoom));

    Gdiplus::Pen centerBox(Gdiplus::Color(255, 255, 255, 255), std::max(1.0f, ScaleF(1.2f, dpi)));
    g.DrawRectangle(&centerBox, static_cast<float>(cx), static_cast<float>(cy),
                    static_cast<float>(zoom), static_cast<float>(zoom));

    int px = std::clamp<int>(pt.x, 0, screen_.width - 1);
    int py = std::clamp<int>(pt.y, 0, screen_.height - 1);
    const uint8_t* pix = screen_.pixels + (static_cast<size_t>(py) * screen_.width + px) * 4;
    uint8_t b = pix[0], gr = pix[1], r = pix[2];

    const auto& fonts = GetFontsForDpi(dpi);
    Gdiplus::SolidBrush textWhite(Gdiplus::Color(255, 240, 242, 246));
    Gdiplus::SolidBrush textMuted(Gdiplus::Color(255, 175, 182, 194));

    int infoTop = my + viewH;
    int padX = ScalePx(8, dpi);
    int tx = mx + padX;
    int ty1 = infoTop + ScalePx(5, dpi);
    int ty2 = infoTop + ScalePx(23, dpi);
    float availW = static_cast<float>(totalW - padX * 2);
    float rowH = static_cast<float>(ScalePx(18, dpi));

    wchar_t line1[64]{};
    RECT active = CurrentActiveRect();
    int aw = std::max<int>(0, active.right - active.left);
    int ah = std::max<int>(0, active.bottom - active.top);
    swprintf_s(line1, L"%d×%d  (%d, %d)", aw, ah, pt.x + screen_.originX, pt.y + screen_.originY);
    g.DrawString(line1, -1, fonts.magFont.get(),
                 Gdiplus::RectF(static_cast<float>(tx), static_cast<float>(ty1), availW, rowH),
                 noWrapFormat_.get(), &textWhite);

    bool showFlash = !flashText_.empty() && (GetTickCount() < flashUntilTick_);
    if (showFlash) {
        Gdiplus::SolidBrush flashBr(Gdiplus::Color(255, 7, 193, 96));
        g.DrawString(flashText_.c_str(), -1, fonts.magFont.get(),
                     Gdiplus::RectF(static_cast<float>(tx), static_cast<float>(ty2), availW, rowH),
                     noWrapFormat_.get(), &flashBr);
    } else {
        int sw = ScalePx(10, dpi);
        Gdiplus::SolidBrush swBr(Gdiplus::Color(255, r, gr, b));
        Gdiplus::Pen swPen(Gdiplus::Color(220, 255, 255, 255), 1.0f);
        g.FillRectangle(&swBr, tx, ty2 + ScalePx(2, dpi), sw, sw);
        g.DrawRectangle(&swPen, tx, ty2 + ScalePx(2, dpi), sw, sw);

        wchar_t line2[64]{};
        swprintf_s(line2, L"#%02X%02X%02X (%d,%d,%d)", r, gr, b, r, gr, b);
        float textOff = static_cast<float>(sw + ScalePx(6, dpi));
        g.DrawString(line2, -1, fonts.magFont.get(),
                     Gdiplus::RectF(static_cast<float>(tx) + textOff, static_cast<float>(ty2), availW - textOff, rowH),
                     noWrapFormat_.get(), &textMuted);
    }

    Gdiplus::Pen outerPen(Gdiplus::Color(220, 255, 255, 255), std::max(1.0f, ScaleF(1.0f, dpi)));
    g.DrawRectangle(&outerPen, mx, my, totalW - 1, totalH - 1);
    Gdiplus::Pen sepPen(Gdiplus::Color(90, 255, 255, 255), 1.0f);
    g.DrawLine(&sepPen, mx, infoTop, mx + totalW, infoTop);
}

void CaptureOverlay::PaintToolbar(Gdiplus::Graphics& g, UINT dpi) {
    if (toolButtons_.empty()) return;

    float rad = ScaleF(7.0f, dpi);
    Gdiplus::SolidBrush barBg(Gdiplus::Color(242, 30, 32, 36));
    Gdiplus::Pen barBorder(Gdiplus::Color(70, 255, 255, 255), 1.0f);

    FillRoundedRect(g, barBg,
                    static_cast<float>(mainBarRect_.left), static_cast<float>(mainBarRect_.top),
                    static_cast<float>(mainBarRect_.right - mainBarRect_.left),
                    static_cast<float>(mainBarRect_.bottom - mainBarRect_.top), rad);
    DrawRoundedRect(g, barBorder,
                    static_cast<float>(mainBarRect_.left), static_cast<float>(mainBarRect_.top),
                    static_cast<float>(mainBarRect_.right - mainBarRect_.left),
                    static_cast<float>(mainBarRect_.bottom - mainBarRect_.top), rad);

    if (brushMode_ && subBarRect_.right > subBarRect_.left) {
        FillRoundedRect(g, barBg,
                        static_cast<float>(subBarRect_.left), static_cast<float>(subBarRect_.top),
                        static_cast<float>(subBarRect_.right - subBarRect_.left),
                        static_cast<float>(subBarRect_.bottom - subBarRect_.top), rad);
        DrawRoundedRect(g, barBorder,
                        static_cast<float>(subBarRect_.left), static_cast<float>(subBarRect_.top),
                        static_cast<float>(subBarRect_.right - subBarRect_.left),
                        static_cast<float>(subBarRect_.bottom - subBarRect_.top), rad);
    }

    const float strokeW = std::max(1.5f, ScaleF(1.7f, dpi));
    const float btnRad  = ScaleF(5.0f, dpi);

    for (const auto& tb : toolButtons_) {
        float x = static_cast<float>(tb.rect.left);
        float y = static_cast<float>(tb.rect.top);
        float w = static_cast<float>(tb.rect.right - tb.rect.left);
        float h = static_cast<float>(tb.rect.bottom - tb.rect.top);
        float cx = x + w * 0.5f;
        float cy = y + h * 0.5f;
        bool hovered = (hoverAction_ == tb.action);

        switch (tb.action) {
            case ToolAction::BrushToggle: {
                if (brushMode_) {
                    Gdiplus::SolidBrush actBg(Gdiplus::Color(255, 7, 193, 96));
                    FillRoundedRect(g, actBg, x, y, w, h, btnRad);
                } else if (hovered) {
                    Gdiplus::SolidBrush hovBg(Gdiplus::Color(55, 255, 255, 255));
                    FillRoundedRect(g, hovBg, x, y, w, h, btnRad);
                }
                Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), strokeW);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                float u = ScaleF(6.5f, dpi);
                Gdiplus::PointF body[5] = {
                    { cx - u * 0.45f, cy + u * 0.85f },
                    { cx + u * 0.85f, cy - u * 0.45f },
                    { cx + u * 0.45f, cy - u * 0.85f },
                    { cx - u * 0.85f, cy + u * 0.45f },
                    { cx - u * 0.45f, cy + u * 0.85f }
                };
                g.DrawLines(&pen, body, 5);
                Gdiplus::PointF tip[3] = {
                    { cx - u * 0.85f, cy + u * 0.45f },
                    { cx - u * 1.00f, cy + u * 1.00f },
                    { cx - u * 0.45f, cy + u * 0.85f }
                };
                g.DrawLines(&pen, tip, 3);
                break;
            }

            case ToolAction::Undo: {
                bool enabled = !strokes_.empty();
                if (enabled && hovered) {
                    Gdiplus::SolidBrush hovBg(Gdiplus::Color(55, 255, 255, 255));
                    FillRoundedRect(g, hovBg, x, y, w, h, btnRad);
                }
                BYTE alpha = enabled ? 255 : 90;
                Gdiplus::Pen pen(Gdiplus::Color(alpha, 240, 242, 246), strokeW);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                float u = ScaleF(6.0f, dpi);
                g.DrawArc(&pen, cx - u * 0.8f, cy - u * 0.3f, u * 1.7f, u * 1.4f, 200.0f, 180.0f);
                g.DrawLine(&pen, cx - u * 0.9f, cy - u * 0.1f, cx - u * 0.35f, cy - u * 0.65f);
                g.DrawLine(&pen, cx - u * 0.9f, cy - u * 0.1f, cx - u * 0.35f, cy + u * 0.35f);
                break;
            }

            case ToolAction::Cancel: {
                if (hovered) {
                    Gdiplus::SolidBrush hovBg(Gdiplus::Color(200, 230, 67, 64));
                    FillRoundedRect(g, hovBg, x, y, w, h, btnRad);
                }
                Gdiplus::Pen pen(Gdiplus::Color(255, 245, 245, 248), strokeW);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                float u = ScaleF(5.2f, dpi);
                g.DrawLine(&pen, cx - u, cy - u, cx + u, cy + u);
                g.DrawLine(&pen, cx + u, cy - u, cx - u, cy + u);
                break;
            }

            case ToolAction::Confirm: {
                if (mode_ == OverlayMode::RecordSelect) {
                    Gdiplus::SolidBrush recBg(hovered ? Gdiplus::Color(255, 255, 82, 72)
                                                      : Gdiplus::Color(255, 232, 56, 48));
                    FillRoundedRect(g, recBg, x, y, w, h, btnRad);
                    float dotR = ScaleF(4.5f, dpi);
                    float dotX = x + ScaleF(13.0f, dpi);
                    Gdiplus::SolidBrush whiteBr(Gdiplus::Color(255, 255, 255, 255));
                    g.FillEllipse(&whiteBr, dotX - dotR, cy - dotR, dotR * 2.0f, dotR * 2.0f);
                    const auto& fonts = GetFontsForDpi(dpi);
                    Gdiplus::StringFormat sf;
                    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                    g.DrawString(L"录屏", -1, fonts.badgeFont.get(),
                                 Gdiplus::RectF(dotX + dotR + ScaleF(5.0f, dpi), y, w - ScaleF(22.0f, dpi), h),
                                 &sf, &whiteBr);
                } else {
                    Gdiplus::SolidBrush okBg(hovered ? Gdiplus::Color(255, 16, 212, 108)
                                                     : Gdiplus::Color(255, 7, 193, 96));
                    FillRoundedRect(g, okBg, x, y, w, h, btnRad);
                    Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), std::max(1.8f, ScaleF(2.0f, dpi)));
                    pen.SetStartCap(Gdiplus::LineCapRound);
                    pen.SetEndCap(Gdiplus::LineCapRound);
                    pen.SetLineJoin(Gdiplus::LineJoinRound);
                    float u = ScaleF(5.5f, dpi);
                    Gdiplus::PointF check[3] = {
                        { cx - u * 1.0f, cy + u * 0.05f },
                        { cx - u * 0.25f, cy + u * 0.8f },
                        { cx + u * 1.15f, cy - u * 0.75f }
                    };
                    g.DrawLines(&pen, check, 3);
                }
                break;
            }

            case ToolAction::Size0:
            case ToolAction::Size1:
            case ToolAction::Size2: {
                bool sel = (brushSizeIndex_ == tb.sizeIdx);
                if (sel) {
                    Gdiplus::SolidBrush actBg(Gdiplus::Color(70, 7, 193, 96));
                    FillRoundedRect(g, actBg, x, y, w, h, ScaleF(4.0f, dpi));
                } else if (hovered) {
                    Gdiplus::SolidBrush hovBg(Gdiplus::Color(45, 255, 255, 255));
                    FillRoundedRect(g, hovBg, x, y, w, h, ScaleF(4.0f, dpi));
                }
                static constexpr float dotR[3] = { 2.4f, 4.4f, 6.8f };
                float r = ScaleF(dotR[tb.sizeIdx], dpi);
                Gdiplus::SolidBrush dotBr(sel ? Gdiplus::Color(255, 7, 193, 96)
                                              : Gdiplus::Color(255, 225, 228, 234));
                g.FillEllipse(&dotBr, cx - r, cy - r, r * 2.0f, r * 2.0f);
                break;
            }

            case ToolAction::Color0:
            case ToolAction::Color1:
            case ToolAction::Color2:
            case ToolAction::Color3:
            case ToolAction::Color4:
            case ToolAction::Color5: {
                bool sel = (brushColor_ == tb.color);
                float r = ScaleF(sel ? 7.5f : 6.5f, dpi);
                Gdiplus::SolidBrush swBr(Gdiplus::Color(255, GetRValue(tb.color), GetGValue(tb.color), GetBValue(tb.color)));
                g.FillEllipse(&swBr, cx - r, cy - r, r * 2.0f, r * 2.0f);
                if (sel) {
                    Gdiplus::Pen ringOuter(Gdiplus::Color(255, 255, 255, 255), std::max(1.5f, ScaleF(1.8f, dpi)));
                    g.DrawEllipse(&ringOuter, cx - r - ScaleF(2.0f, dpi), cy - r - ScaleF(2.0f, dpi),
                                  (r + ScaleF(2.0f, dpi)) * 2.0f, (r + ScaleF(2.0f, dpi)) * 2.0f);
                } else {
                    Gdiplus::Pen subtleRing(Gdiplus::Color(180, 255, 255, 255), std::max(1.2f, ScaleF(1.2f, dpi)));
                    g.DrawEllipse(&subtleRing, cx - r, cy - r, r * 2.0f, r * 2.0f);
                }
                break;
            }

            default:
                break;
        }
    }

    if (mode_ == OverlayMode::Screenshot && toolButtons_.size() >= 3) {
        float divX = (toolButtons_[1].rect.right + toolButtons_[2].rect.left) * 0.5f;
        Gdiplus::Pen divPen(Gdiplus::Color(60, 255, 255, 255), 1.0f);
        g.DrawLine(&divPen, divX, mainBarRect_.top + ScaleF(8.0f, dpi),
                   divX, mainBarRect_.bottom - ScaleF(8.0f, dpi));
    }
    if (brushMode_ && toolButtons_.size() >= 8) {
        float divX = (toolButtons_[6].rect.right + toolButtons_[7].rect.left) * 0.5f;
        Gdiplus::Pen divPen(Gdiplus::Color(60, 255, 255, 255), 1.0f);
        g.DrawLine(&divPen, divX, subBarRect_.top + ScaleF(6.0f, dpi),
                   divX, subBarRect_.bottom - ScaleF(6.0f, dpi));
    }
}

void CaptureOverlay::PaintBrushCursorPreview(Gdiplus::Graphics& g, POINT pt, UINT dpi) {
    float d = CurrentBrushWidthPx(dpi);
    float r = std::max(2.5f, d * 0.5f);
    Gdiplus::Pen outer(Gdiplus::Color(220, 255, 255, 255), 1.5f);
    Gdiplus::Pen inner(Gdiplus::Color(220, GetRValue(brushColor_), GetGValue(brushColor_), GetBValue(brushColor_)), 1.2f);
    g.DrawEllipse(&outer, pt.x - r - 1.0f, pt.y - r - 1.0f, (r + 1.0f) * 2.0f, (r + 1.0f) * 2.0f);
    g.DrawEllipse(&inner, pt.x - r, pt.y - r, r * 2.0f, r * 2.0f);
}

void CaptureOverlay::RenderDirtyRegion(const RECT& dirty) {
    const int dirtyW = dirty.right - dirty.left;
    const int dirtyH = dirty.bottom - dirty.top;
    if (dirtyW <= 0 || dirtyH <= 0) return;

    const RECT activeRect = CurrentActiveRect();

    // 1. Live dirty-rect dimmed backdrop + bright cutout in one single pass (P1 + P3 + S3)
    FillBackbufferDirty(dirty, activeRect);

    // 2. Vector overlays clipped strictly to dirty rect
    Gdiplus::Graphics g(backDC_);
    g.SetClip(Gdiplus::Rect(dirty.left, dirty.top, dirtyW, dirtyH));
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    const UINT cursorDpi = GetDpiAtLocal(cursorLocal_);
    if (IsRectNonEmpty(activeRect)) {
        PaintStrokes(g, activeRect, dirty);

        const UINT selDpi = GetDpiAtLocal(POINT{ activeRect.left, activeRect.top });
        const int chromePad = ScalePx(10, selDpi);
        RECT chromeBounds{
            activeRect.left - chromePad, activeRect.top - chromePad,
            activeRect.right + chromePad, activeRect.bottom + chromePad
        };
        if (RectsIntersect(dirty, chromeBounds)) {
            bool showHandles = (state_ == State::Selected || state_ == State::Moving || state_ == State::Resizing);
            PaintSelectionChrome(g, activeRect, showHandles, selDpi);
        }

        RECT badgeRect = ComputeBadgeRect(activeRect);
        if (IsRectNonEmpty(badgeRect) && RectsIntersect(dirty, badgeRect)) {
            PaintDimensionBadge(g, activeRect, badgeRect, selDpi);
        }
    }

    if (state_ == State::Selected || state_ == State::Drawing) {
        bool barVisible = RectsIntersect(dirty, mainBarRect_) ||
                          (brushMode_ && RectsIntersect(dirty, subBarRect_));
        if (barVisible) {
            UINT barDpi = GetDpiAtLocal(POINT{ (mainBarRect_.left + mainBarRect_.right) / 2, mainBarRect_.top });
            PaintToolbar(g, barDpi);
        }
        RECT brushCurRect = ComputeBrushCursorRect(cursorLocal_);
        if (IsRectNonEmpty(brushCurRect) && RectsIntersect(dirty, brushCurRect)) {
            PaintBrushCursorPreview(g, cursorLocal_, cursorDpi);
        }
    }

    RECT magRect = ComputeMagnifierRect(cursorLocal_);
    if (IsRectNonEmpty(magRect) && RectsIntersect(dirty, magRect)) {
        PaintMagnifier(g, cursorLocal_, magRect, dirty, cursorDpi);
    }
}

void CaptureOverlay::OnPaint() {
    if (!hwnd_) return;

    // Guarantee any uncommitted state diff is unioned into Windows' hrgnUpdate BEFORE BeginPaint
    // snapshots ps.rcPaint and paintDC's clip region, preventing partial-paint state desync!
    InvalidateDirtyOverlay(false);

    PAINTSTRUCT ps{};
    HDC paintDC = BeginPaint(hwnd_, &ps);
    if (!paintDC || !backDC_ || !backPixels_ || !screen_.Valid()) {
        EndPaint(hwnd_, &ps);
        return;
    }

    // P1: Clip ALL compositing and presentation strictly to dirty rectangle ps.rcPaint
    RECT dirty{
        std::clamp<LONG>(ps.rcPaint.left, 0, screen_.width),
        std::clamp<LONG>(ps.rcPaint.top, 0, screen_.height),
        std::clamp<LONG>(ps.rcPaint.right, 0, screen_.width),
        std::clamp<LONG>(ps.rcPaint.bottom, 0, screen_.height)
    };
    if (!IsRectNonEmpty(dirty)) {
        EndPaint(hwnd_, &ps);
        return;
    }

    if (dirty.left <= 0 && dirty.top <= 0 &&
        dirty.right >= screen_.width && dirty.bottom >= screen_.height) {
        initialFullPaintDone_ = true;
    }

    RenderDirtyRegion(dirty);

    // 3. Blit ONLY the dirty rectangle to screen
    const int dirtyW = dirty.right - dirty.left;
    const int dirtyH = dirty.bottom - dirty.top;
    BitBlt(paintDC, dirty.left, dirty.top, dirtyW, dirtyH, backDC_, dirty.left, dirty.top, SRCCOPY);
    EndPaint(hwnd_, &ps);
}

} // namespace dc
