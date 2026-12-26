#include "overlay.h"
#include "resource.h"
#include "../common/dpi.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dc {

namespace {

constexpr const wchar_t* kOverlayClassName = L"DCscreenshot_CaptureOverlay_Wnd";

bool PointInRectInclusive(POINT pt, const RECT& r) {
    return pt.x >= r.left && pt.x <= r.right && pt.y >= r.top && pt.y <= r.bottom;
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
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

} // namespace

CaptureOverlay::~CaptureOverlay() {
    Cleanup();
}

bool CaptureOverlay::Start(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg, FinishCallback onFinish) {
    if (IsActive()) return false;

    hInst_ = hInst;
    ownerHwnd_ = ownerHwnd;
    cfg_ = cfg;
    onFinish_ = std::move(onFinish);

    brushColor_ = cfg.brushColor;
    brushSizeIndex_ = std::clamp(cfg.brushSizeIndex, 0, 2);
    brushMode_ = false;
    strokes_.clear();
    currentStroke_.points.clear();
    toolButtons_.clear();
    hoverAction_ = ToolAction::None;
    flashText_.clear();
    flashUntilTick_ = 0;

    // Capture screen BEFORE creating overlay so our overlay never appears in the shot
    if (!CaptureVirtualScreen(cfg_.hdrToneMapping, screen_)) {
        return false;
    }

    // Snapshot window hierarchy in Z-order BEFORE creating overlay
    detector_.Snapshot(screen_.originX, screen_.originY, screen_.width, screen_.height);

    // Prepare cached offscreen DCs
    HDC screenDC = GetDC(nullptr);
    origDC_ = CreateCompatibleDC(screenDC);
    origOld_ = SelectObject(origDC_, screen_.hBitmap);

    dimDC_ = CreateCompatibleDC(screenDC);
    dimOld_ = SelectObject(dimDC_, screen_.hDimBitmap ? screen_.hDimBitmap : screen_.hBitmap);

    backDC_ = CreateCompatibleDC(screenDC);
    backBmp_ = CreateCompatibleBitmap(screenDC, screen_.width, screen_.height);
    backOld_ = SelectObject(backDC_, backBmp_);
    ReleaseDC(nullptr, screenDC);

    // Register window class once
    WNDCLASSEXW wc{};
    if (!GetClassInfoExW(hInst_, kOverlayClassName, &wc)) {
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClassName;
        RegisterClassExW(&wc);
    }

    // Initialize cursor & hover window rect immediately (hybrid whole-window / sub-component mode)
    POINT screenPt{};
    GetCursorPos(&screenPt);
    cursorLocal_ = POINT{ screenPt.x - screen_.originX, screenPt.y - screen_.originY };
    state_ = State::Hovering;
    hoverWindowId_ = -2;
    hoverLevel_ = 0;
    hoverLevelCount_ = 1;
    hoverManualOverride_ = false;
    UpdateHoverTarget(cursorLocal_, true);
    selRect_ = RECT{};

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"DCscreenshot Overlay",
        WS_POPUP | WS_VISIBLE,
        screen_.originX, screen_.originY,
        screen_.width, screen_.height,
        nullptr, nullptr, hInst_, this);

    if (!hwnd_) {
        Cleanup();
        return false;
    }

    if (cfg_.deepComponentDetect) {
        uiaScanner_.Start(hwnd_, WM_APP_UIA_RESULT, screen_.originX, screen_.originY);
        UpdateHoverTarget(cursorLocal_, true, true);
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, screen_.originX, screen_.originY,
                 screen_.width, screen_.height, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void CaptureOverlay::Cancel() {
    if (!hwnd_) return;
    auto cb = std::move(onFinish_);
    COLORREF col = brushColor_;
    int sz = brushSizeIndex_;
    Cleanup();
    if (cb) {
        cb(false, ExportResult{}, col, sz);
    }
}

void CaptureOverlay::ConfirmAndExport() {
    if (!hwnd_) return;
    RECT finalSel = selRect_;
    if (finalSel.right - finalSel.left < 1 || finalSel.bottom - finalSel.top < 1) {
        Cancel();
        return;
    }

    // Hide overlay immediately so user gets instant snappy feedback
    ShowWindow(hwnd_, SW_HIDE);

    ExportResult res = ExportScreenshot(screen_, finalSel, strokes_, cfg_, ownerHwnd_);
    auto cb = std::move(onFinish_);
    COLORREF col = brushColor_;
    int sz = brushSizeIndex_;
    Cleanup();
    if (cb) {
        cb(true, res, col, sz);
    }
}

void CaptureOverlay::Cleanup() {
    uiaScanner_.Stop();
    if (hwnd_) {
        if (GetCapture() == hwnd_) ReleaseCapture();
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
    }
    if (dimDC_) {
        if (dimOld_) SelectObject(dimDC_, dimOld_);
        DeleteDC(dimDC_);
        dimDC_ = nullptr;
        dimOld_ = nullptr;
    }
    if (origDC_) {
        if (origOld_) SelectObject(origDC_, origOld_);
        DeleteDC(origDC_);
        origDC_ = nullptr;
        origOld_ = nullptr;
    }
    screen_.Release();
    strokes_.clear();
    currentStroke_.points.clear();
    toolButtons_.clear();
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
            if (state_ == State::DraggingNew || state_ == State::Moving ||
                state_ == State::Resizing || state_ == State::Drawing) {
                if (state_ == State::Drawing && !currentStroke_.points.empty()) {
                    strokes_.push_back(std::move(currentStroke_));
                    currentStroke_.points.clear();
                }
                if (selRect_.right > selRect_.left && selRect_.bottom > selRect_.top) {
                    state_ = State::Selected;
                    UpdateToolbarLayout();
                } else {
                    state_ = State::Hovering;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

RECT CaptureOverlay::GetMonitorRectLocal(POINT localPt) const {
    POINT spt{ localPt.x + screen_.originX, localPt.y + screen_.originY };
    HMONITOR mon = MonitorFromPoint(spt, MONITOR_DEFAULTTONEAREST);
    if (mon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            return RECT{
                mi.rcMonitor.left - screen_.originX,
                mi.rcMonitor.top - screen_.originY,
                mi.rcMonitor.right - screen_.originX,
                mi.rcMonitor.bottom - screen_.originY
            };
        }
    }
    return RECT{ 0, 0, screen_.width, screen_.height };
}

UINT CaptureOverlay::GetDpiAtLocal(POINT localPt) const {
    return GetMonitorDpiAtPoint(POINT{ localPt.x + screen_.originX, localPt.y + screen_.originY });
}

RECT CaptureOverlay::NormalizeClamped(POINT a, POINT b) const {
    RECT r;
    r.left   = std::clamp<LONG>(std::min(a.x, b.x), 0, screen_.width);
    r.top    = std::clamp<LONG>(std::min(a.y, b.y), 0, screen_.height);
    r.right  = std::clamp<LONG>(std::max(a.x, b.x), 0, screen_.width);
    r.bottom = std::clamp<LONG>(std::max(a.y, b.y), 0, screen_.height);
    return r;
}

float CaptureOverlay::CurrentBrushWidthPx(UINT dpi) const {
    static constexpr float kDpWidths[3] = { 2.5f, 5.5f, 11.0f };
    int idx = std::clamp(brushSizeIndex_, 0, 2);
    return std::max(2.0f, ScaleF(kDpWidths[idx], dpi));
}

void CaptureOverlay::UpdateToolbarLayout() {
    toolButtons_.clear();
    mainBarRect_ = RECT{};
    subBarRect_ = RECT{};

    if (selRect_.right <= selRect_.left || selRect_.bottom <= selRect_.top) return;

    POINT anchorPt{ (selRect_.left + selRect_.right) / 2, selRect_.bottom };
    UINT dpi = GetDpiAtLocal(anchorPt);
    RECT mon = GetMonitorRectLocal(anchorPt);

    const int padX   = ScalePx(8, dpi);
    const int padY   = ScalePx(6, dpi);
    const int btnW   = ScalePx(34, dpi);
    const int btnH   = ScalePx(30, dpi);
    const int okBtnW = ScalePx(54, dpi);
    const int gap    = ScalePx(4, dpi);
    const int sepW   = ScalePx(9, dpi);
    const int margin = ScalePx(8, dpi);

    // Main bar: [Brush] [Undo] | [Cancel] [Confirm]
    int mainW = padX * 2 + btnW + gap + btnW + sepW + btnW + gap + okBtnW;
    int mainH = padY * 2 + btnH;

    // Sub bar (when brush active): [S] [M] [L] | [c0] [c1] [c2] [c3] [c4] [c5]
    const int subBtn = ScalePx(24, dpi);
    const int subGap = ScalePx(5, dpi);
    const int subPadX = ScalePx(10, dpi);
    const int subPadY = ScalePx(6, dpi);
    int subW = subPadX * 2 + subBtn * 3 + subGap * 2 + sepW + subBtn * 6 + subGap * 5;
    int subH = subPadY * 2 + subBtn;

    int totalNeededH = mainH + (brushMode_ ? (ScalePx(6, dpi) + subH) : 0);

    // Place right-aligned under selection, or flip above, or tuck inside bottom
    int barX = selRect_.right - mainW;
    if (barX < mon.left + margin) barX = mon.left + margin;
    if (barX + mainW > mon.right - margin) barX = mon.right - margin - mainW;

    int barY = selRect_.bottom + margin;
    bool subBelow = true;
    if (barY + totalNeededH > mon.bottom - margin) {
        // Try above selection
        int aboveY = selRect_.top - margin - mainH;
        if (aboveY - (brushMode_ ? (ScalePx(6, dpi) + subH) : 0) >= mon.top + margin) {
            barY = aboveY;
            subBelow = false;
        } else {
            // Tuck inside bottom of selection
            barY = selRect_.bottom - margin - totalNeededH;
            if (barY < mon.top + margin) barY = mon.top + margin;
            subBelow = true;
        }
    }

    mainBarRect_ = RECT{ barX, barY, barX + mainW, barY + mainH };

    int cx = barX + padX;
    int cy = barY + padY;
    toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::BrushToggle, 0, 0 });
    cx += btnW + gap;
    toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::Undo, 0, 0 });
    cx += btnW + sepW;
    toolButtons_.push_back({ RECT{ cx, cy, cx + btnW, cy + btnH }, ToolAction::Cancel, 0, 0 });
    cx += btnW + gap;
    toolButtons_.push_back({ RECT{ cx, cy, cx + okBtnW, cy + btnH }, ToolAction::Confirm, 0, 0 });

    if (brushMode_) {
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

    // 1. Toolbar buttons have highest priority
    for (const auto& tb : toolButtons_) {
        if (PointInRectInclusive(pt, tb.rect)) {
            if (outAction) *outAction = tb.action;
            return HitZone::ToolbarBtn;
        }
    }
    if (PointInRectInclusive(pt, mainBarRect_) || (brushMode_ && PointInRectInclusive(pt, subBarRect_))) {
        return HitZone::ToolbarBtn;
    }

    // 2. When brush mode is active, clicks inside selection draw rather than resize/move
    if (brushMode_) {
        if (PointInRectInclusive(pt, selRect_)) {
            return HitZone::InsideSel;
        }
        return HitZone::None;
    }

    // 3. 8 resize handles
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

    // Also allow grabbing edges directly (within +/- 4dp) for effortless WeChat-style resizing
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
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        case ToolAction::Undo:
            if (!strokes_.empty()) {
                strokes_.pop_back();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;
        case ToolAction::Cancel:
            Cancel();
            break;
        case ToolAction::Confirm:
            ConfirmAndExport();
            break;
        case ToolAction::Size0: brushSizeIndex_ = 0; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Size1: brushSizeIndex_ = 1; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Size2: brushSizeIndex_ = 2; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color0: brushColor_ = kPaletteColors[0]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color1: brushColor_ = kPaletteColors[1]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color2: brushColor_ = kPaletteColors[2]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color3: brushColor_ = kPaletteColors[3]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color4: brushColor_ = kPaletteColors[4]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        case ToolAction::Color5: brushColor_ = kPaletteColors[5]; InvalidateRect(hwnd_, nullptr, FALSE); break;
        default:
            break;
    }
}

void CaptureOverlay::OnLButtonDown(POINT pt) {
    cursorLocal_ = pt;

    if (state_ == State::Hovering) {
        dragStart_ = pt;
        movedEnoughForDrag_ = false;
        state_ = State::DraggingNew;
        SetCapture(hwnd_);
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
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }

        if (hz == HitZone::InsideSel) {
            dragStart_ = pt;
            dragOrigSel_ = selRect_;
            state_ = State::Moving;
            SetCapture(hwnd_);
            return;
        }

        if (hz >= HitZone::HandleNW && hz <= HitZone::HandleSE) {
            dragStart_ = pt;
            dragOrigSel_ = selRect_;
            activeResizeZone_ = hz;
            state_ = State::Resizing;
            SetCapture(hwnd_);
            return;
        }
    }
}

void CaptureOverlay::OnMouseMove(POINT pt) {
    cursorLocal_ = pt;

    switch (state_) {
        case State::Hovering:
            UpdateHoverTarget(pt, true);
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;

        case State::DraggingNew: {
            int dx = std::abs(pt.x - dragStart_.x);
            int dy = std::abs(pt.y - dragStart_.y);
            if (!movedEnoughForDrag_ && (dx >= 4 || dy >= 4)) {
                movedEnoughForDrag_ = true;
            }
            if (movedEnoughForDrag_) {
                selRect_ = NormalizeClamped(dragStart_, pt);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;
        }

        case State::Moving: {
            int dx = pt.x - dragStart_.x;
            int dy = pt.y - dragStart_.y;
            int w = dragOrigSel_.right - dragOrigSel_.left;
            int h = dragOrigSel_.bottom - dragOrigSel_.top;
            int nx = std::clamp<int>(dragOrigSel_.left + dx, 0, screen_.width - w);
            int ny = std::clamp<int>(dragOrigSel_.top + dy, 0, screen_.height - h);
            selRect_ = RECT{ nx, ny, nx + w, ny + h };
            InvalidateRect(hwnd_, nullptr, FALSE);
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
            selRect_ = NormalizeClamped(POINT{ l, t }, POINT{ r, b });
            if (selRect_.right - selRect_.left < 2) selRect_.right = std::min(selRect_.left + 2, static_cast<LONG>(screen_.width));
            if (selRect_.bottom - selRect_.top < 2) selRect_.bottom = std::min(selRect_.top + 2, static_cast<LONG>(screen_.height));
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        }

        case State::Drawing: {
            POINT clamped{
                std::clamp(pt.x, selRect_.left, selRect_.right),
                std::clamp(pt.y, selRect_.top, selRect_.bottom)
            };
            if (currentStroke_.points.empty() ||
                std::abs(clamped.x - currentStroke_.points.back().x) >= 1 ||
                std::abs(clamped.y - currentStroke_.points.back().y) >= 1) {
                currentStroke_.points.push_back(clamped);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;
        }

        case State::Selected: {
            ToolAction act = ToolAction::None;
            HitTest(pt, &act);
            if (act != hoverAction_ || brushMode_) {
                hoverAction_ = act;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;
        }
    }

    UpdateCursor(pt);
}

void CaptureOverlay::OnLButtonUp(POINT pt) {
    cursorLocal_ = pt;

    if (state_ == State::DraggingNew) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (!movedEnoughForDrag_) {
            // Single click selects the auto-detected window under cursor!
            selRect_ = hoverRect_;
        } else {
            selRect_ = NormalizeClamped(dragStart_, pt);
        }

        if (selRect_.right - selRect_.left >= 2 && selRect_.bottom - selRect_.top >= 2) {
            state_ = State::Selected;
            UpdateToolbarLayout();
        } else {
            state_ = State::Hovering;
            UpdateHoverTarget(pt, true);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (state_ == State::Moving || state_ == State::Resizing) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        state_ = State::Selected;
        UpdateToolbarLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (state_ == State::Drawing) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (!currentStroke_.points.empty()) {
            strokes_.push_back(std::move(currentStroke_));
            currentStroke_.points.clear();
        }
        state_ = State::Selected;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
}

void CaptureOverlay::OnLButtonDblClk(POINT pt) {
    if (state_ == State::Selected && !brushMode_) {
        ToolAction act = ToolAction::None;
        HitZone hz = HitTest(pt, &act);
        if (hz == HitZone::InsideSel) {
            ConfirmAndExport();
        }
    }
}

void CaptureOverlay::OnRButtonUp(POINT pt) {
    cursorLocal_ = pt;
    if (state_ == State::Hovering) {
        Cancel();
        return;
    }
    if (state_ == State::Selected) {
        if (brushMode_) {
            // First right-click exits brush mode for effortless switching back to resize/move
            brushMode_ = false;
            UpdateToolbarLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else {
            // Reset back to hover-to-select (WeChat-style), second right-click closes overlay
            strokes_.clear();
            selRect_ = RECT{};
            toolButtons_.clear();
            state_ = State::Hovering;
            hoverManualOverride_ = false;
            UpdateHoverTarget(pt, true);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void CaptureOverlay::UpdateHoverTarget(POINT pt, bool resetLevelIfWindowChanged, bool requestUia) {
    auto hit = detector_.HitTestHierarchyLocal(pt);
    hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));

    // Keep manual wheel/Tab override while pointer stays near the scroll anchor in the same window;
    // once pointer moves onto another region or window, smoothly resume automatic hybrid mode!
    if (hoverManualOverride_) {
        int moveDist = std::abs(pt.x - hoverOverrideAnchor_.x) + std::abs(pt.y - hoverOverrideAnchor_.y);
        if ((resetLevelIfWindowChanged && hit.windowId != hoverWindowId_) || moveDist > 24) {
            hoverManualOverride_ = false;
        }
    }

    hoverWindowId_ = hit.windowId;
    if (!hoverManualOverride_) {
        hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
    } else {
        hoverLevel_ = std::clamp(hoverLevel_, 0, hoverLevelCount_ - 1);
    }
    hoverRect_ = hit.rects.empty() ? RECT{ 0, 0, screen_.width, screen_.height } : hit.rects[hoverLevel_];

    if (requestUia && cfg_.deepComponentDetect && hit.windowId >= 0) {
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
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CaptureOverlay::OnMouseWheel(int delta) {
    if (state_ != State::Hovering) return;
    auto hit = detector_.HitTestHierarchyLocal(cursorLocal_);
    hoverWindowId_ = hit.windowId;
    hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));
    if (hoverLevelCount_ <= 1) return;

    if (!hoverManualOverride_) {
        hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
    }

    if (delta < 0) {
        // Scroll down: drill into sub-region
        if (hoverLevel_ + 1 < hoverLevelCount_) ++hoverLevel_;
    } else if (delta > 0) {
        // Scroll up: expand back toward whole window
        if (hoverLevel_ > 0) --hoverLevel_;
    }
    hoverManualOverride_ = true;
    hoverOverrideAnchor_ = cursorLocal_;
    hoverRect_ = hit.rects[hoverLevel_];
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CaptureOverlay::OnKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE) {
        Cancel();
        return;
    }
    if (vk == VK_TAB && state_ == State::Hovering) {
        auto hit = detector_.HitTestHierarchyLocal(cursorLocal_);
        hoverWindowId_ = hit.windowId;
        hoverLevelCount_ = std::max(1, static_cast<int>(hit.rects.size()));
        if (hoverLevelCount_ > 1) {
            if (!hoverManualOverride_) {
                hoverLevel_ = std::clamp(hit.defaultLevel, 0, hoverLevelCount_ - 1);
            }
            hoverLevel_ = (hoverLevel_ + 1) % hoverLevelCount_;
            hoverManualOverride_ = true;
            hoverOverrideAnchor_ = cursorLocal_;
            hoverRect_ = hit.rects[hoverLevel_];
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }
    if (vk == VK_RETURN && state_ == State::Selected) {
        ConfirmAndExport();
        return;
    }
    if (vk == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000)) {
        if (!strokes_.empty()) {
            strokes_.pop_back();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }
    if (vk == 'B' && state_ == State::Selected) {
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
        InvalidateRect(hwnd_, nullptr, FALSE);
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

void CaptureOverlay::PaintStrokes(Gdiplus::Graphics& g, const RECT& clipRect) {
    if (strokes_.empty() && currentStroke_.points.empty()) return;

    Gdiplus::GraphicsState saved = g.Save();
    g.SetClip(Gdiplus::Rect(clipRect.left, clipRect.top,
                            clipRect.right - clipRect.left, clipRect.bottom - clipRect.top));

    auto drawOne = [&](const BrushStroke& s) {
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
    };

    for (const auto& s : strokes_) drawOne(s);
    if (!currentStroke_.points.empty()) drawOne(currentStroke_);
    g.Restore(saved);
}

void CaptureOverlay::PaintSelectionChrome(Gdiplus::Graphics& g, const RECT& r, bool showHandles, UINT dpi) {
    float bw = std::max(2.0f, ScaleF(1.6f, dpi));
    Gdiplus::Pen borderPen(Gdiplus::Color(255, 7, 193, 96), bw); // WeChat emerald green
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
    Gdiplus::Pen ringPen(Gdiplus::Color(255, 7, 193, 96), std::max(1.5f, ScaleF(1.4f, dpi)));
    for (const auto& hp : handles) {
        g.FillEllipse(&fillWhite, hp.X - hr, hp.Y - hr, hr * 2.0f, hr * 2.0f);
        g.DrawEllipse(&ringPen, hp.X - hr, hp.Y - hr, hr * 2.0f, hr * 2.0f);
    }
}

void CaptureOverlay::PaintDimensionBadge(Gdiplus::Graphics& g, const RECT& r, UINT dpi) {
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;

    wchar_t text[64]{};
    swprintf_s(text, L"%d × %d", w, h);

    Gdiplus::FontFamily ff(L"Microsoft YaHei UI");
    Gdiplus::Font font(&ff, ScaleF(11.5f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::RectF textBox{};
    g.MeasureString(text, -1, &font, Gdiplus::PointF(0, 0), &textBox);

    float padX = ScaleF(8.0f, dpi);
    float padY = ScaleF(4.0f, dpi);
    float bw = textBox.Width + padX * 2.0f;
    float bh = textBox.Height + padY * 2.0f;
    float gap = ScaleF(6.0f, dpi);

    RECT mon = GetMonitorRectLocal(POINT{ r.left, r.top });
    float bx = static_cast<float>(r.left);
    float by = static_cast<float>(r.top) - bh - gap;
    if (by < mon.top + gap) {
        by = static_cast<float>(r.top) + gap;
        bx = static_cast<float>(r.left) + gap;
    }
    if (bx + bw > mon.right - gap) bx = static_cast<float>(mon.right) - gap - bw;
    if (bx < mon.left + gap) bx = static_cast<float>(mon.left) + gap;

    Gdiplus::SolidBrush bg(Gdiplus::Color(218, 22, 24, 28));
    Gdiplus::Pen border(Gdiplus::Color(70, 255, 255, 255), 1.0f);
    float rad = ScaleF(4.0f, dpi);
    FillRoundedRect(g, bg, bx, by, bw, bh, rad);
    DrawRoundedRect(g, border, bx, by, bw, bh, rad);

    Gdiplus::SolidBrush fg(Gdiplus::Color(255, 245, 247, 250));
    g.DrawString(text, -1, &font, Gdiplus::PointF(bx + padX, by + padY), &fg);
}

void CaptureOverlay::PaintMagnifier(Gdiplus::Graphics& g, HDC dstDC, POINT pt, UINT dpi) {
    // Neighborhood in physical pixels (odd counts so center pixel is exact)
    constexpr int sampleW = 21;
    constexpr int sampleH = 15;
    const int zoom = std::max(6, ScalePx(8, dpi));
    const int viewW = sampleW * zoom;
    const int viewH = sampleH * zoom;
    const int infoH = ScalePx(44, dpi);
    const int totalW = viewW;
    const int totalH = viewH + infoH;
    const int offset = ScalePx(18, dpi);
    const int margin = ScalePx(8, dpi);

    RECT mon = GetMonitorRectLocal(pt);
    int mx = pt.x + offset;
    int my = pt.y + offset;
    if (mx + totalW > mon.right - margin) mx = pt.x - offset - totalW;
    if (my + totalH > mon.bottom - margin) my = pt.y - offset - totalH;
    if (mx < mon.left + margin) mx = mon.left + margin;
    if (my < mon.top + margin) my = mon.top + margin;

    // Outer dark card
    Gdiplus::SolidBrush cardBg(Gdiplus::Color(242, 24, 26, 30));
    g.FillRectangle(&cardBg, mx, my, totalW, totalH);

    // Nearest-neighbor magnified pixel grid from original un-dimmed screen
    // Use g.GetHDC()/ReleaseHDC() so raw GDI StretchBlt never conflicts with GDI+ DC state
    int srcX = pt.x - sampleW / 2;
    int srcY = pt.y - sampleH / 2;
    int validL = std::max(0, srcX);
    int validT = std::max(0, srcY);
    int validR = std::min(screen_.width, srcX + sampleW);
    int validB = std::min(screen_.height, srcY + sampleH);
    if (validR > validL && validB > validT) {
        (void)dstDC;
        HDC gdc = g.GetHDC();
        if (gdc) {
            int oldStretch = SetStretchBltMode(gdc, COLORONCOLOR);
            int dstX = mx + (validL - srcX) * zoom;
            int dstY = my + (validT - srcY) * zoom;
            StretchBlt(gdc, dstX, dstY, (validR - validL) * zoom, (validB - validT) * zoom,
                       origDC_, validL, validT, validR - validL, validB - validT, SRCCOPY);
            SetStretchBltMode(gdc, oldStretch);
            g.ReleaseHDC(gdc);
        }
    }

    // Center pixel crosshair & highlight box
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

    // Read center pixel RGB
    int px = std::clamp<int>(pt.x, 0, screen_.width - 1);
    int py = std::clamp<int>(pt.y, 0, screen_.height - 1);
    const uint8_t* pix = screen_.pixels + (static_cast<size_t>(py) * screen_.width + px) * 4;
    uint8_t b = pix[0], gr = pix[1], r = pix[2];

    // Info footer text (clipped strictly inside card bounds)
    Gdiplus::FontFamily ff(L"Microsoft YaHei UI");
    Gdiplus::Font font(&ff, ScaleF(10.0f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush textWhite(Gdiplus::Color(255, 240, 242, 246));
    Gdiplus::SolidBrush textMuted(Gdiplus::Color(255, 175, 182, 194));
    Gdiplus::StringFormat sf;
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

    int infoTop = my + viewH;
    int padX = ScalePx(8, dpi);
    int tx = mx + padX;
    int ty1 = infoTop + ScalePx(5, dpi);
    int ty2 = infoTop + ScalePx(23, dpi);
    float availW = static_cast<float>(totalW - padX * 2);
    float rowH = static_cast<float>(ScalePx(18, dpi));

    // Line 1: active rect size + cursor pixel coordinates
    wchar_t line1[64]{};
    RECT active = (state_ == State::Hovering) ? hoverRect_ : selRect_;
    int aw = std::max<int>(0, active.right - active.left);
    int ah = std::max<int>(0, active.bottom - active.top);
    swprintf_s(line1, L"%d×%d  (%d, %d)", aw, ah, pt.x + screen_.originX, pt.y + screen_.originY);
    g.DrawString(line1, -1, &font, Gdiplus::RectF(static_cast<float>(tx), static_cast<float>(ty1), availW, rowH), &sf, &textWhite);

    // Line 2: color swatch + HEX / RGB (or flash notice)
    bool showFlash = !flashText_.empty() && (GetTickCount() < flashUntilTick_);
    if (showFlash) {
        Gdiplus::SolidBrush flashBr(Gdiplus::Color(255, 7, 193, 96));
        g.DrawString(flashText_.c_str(), -1, &font, Gdiplus::RectF(static_cast<float>(tx), static_cast<float>(ty2), availW, rowH), &sf, &flashBr);
    } else {
        int sw = ScalePx(10, dpi);
        Gdiplus::SolidBrush swBr(Gdiplus::Color(255, r, gr, b));
        Gdiplus::Pen swPen(Gdiplus::Color(220, 255, 255, 255), 1.0f);
        g.FillRectangle(&swBr, tx, ty2 + ScalePx(2, dpi), sw, sw);
        g.DrawRectangle(&swPen, tx, ty2 + ScalePx(2, dpi), sw, sw);

        wchar_t line2[64]{};
        swprintf_s(line2, L"#%02X%02X%02X (%d,%d,%d)", r, gr, b, r, gr, b);
        float textOff = static_cast<float>(sw + ScalePx(6, dpi));
        g.DrawString(line2, -1, &font,
                     Gdiplus::RectF(static_cast<float>(tx) + textOff, static_cast<float>(ty2), availW - textOff, rowH),
                     &sf, &textMuted);
    }

    // Crisp outer border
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
                // Crisp unmistakable vector pencil/brush icon
                Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), strokeW);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                float u = ScaleF(6.5f, dpi);
                // Diagonal pencil body outline + nib
                Gdiplus::PointF body[5] = {
                    { cx - u * 0.45f, cy + u * 0.85f },
                    { cx + u * 0.85f, cy - u * 0.45f },
                    { cx + u * 0.45f, cy - u * 0.85f },
                    { cx - u * 0.85f, cy + u * 0.45f },
                    { cx - u * 0.45f, cy + u * 0.85f }
                };
                g.DrawLines(&pen, body, 5);
                // Pencil tip triangle pointing bottom-left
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
                // Curved undo arrow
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

    // Subtle vertical divider in main bar (between Undo and Cancel)
    if (toolButtons_.size() >= 3) {
        float divX = (toolButtons_[1].rect.right + toolButtons_[2].rect.left) * 0.5f;
        Gdiplus::Pen divPen(Gdiplus::Color(60, 255, 255, 255), 1.0f);
        g.DrawLine(&divPen, divX, mainBarRect_.top + ScaleF(8.0f, dpi),
                   divX, mainBarRect_.bottom - ScaleF(8.0f, dpi));
    }
    // Subtle vertical divider in sub bar (between Size2 and Color0)
    if (brushMode_ && toolButtons_.size() >= 8) {
        float divX = (toolButtons_[6].rect.right + toolButtons_[7].rect.left) * 0.5f;
        Gdiplus::Pen divPen(Gdiplus::Color(60, 255, 255, 255), 1.0f);
        g.DrawLine(&divPen, divX, subBarRect_.top + ScaleF(6.0f, dpi),
                   divX, subBarRect_.bottom - ScaleF(6.0f, dpi));
    }
}

void CaptureOverlay::PaintBrushCursorPreview(Gdiplus::Graphics& g, POINT pt, UINT dpi) {
    if (!brushMode_) return;
    if (state_ != State::Selected && state_ != State::Drawing) return;
    if (!PointInRectInclusive(pt, selRect_)) return;
    if (PointInRectInclusive(pt, mainBarRect_) || PointInRectInclusive(pt, subBarRect_)) return;

    float d = CurrentBrushWidthPx(dpi);
    float r = std::max(2.5f, d * 0.5f);
    Gdiplus::Pen outer(Gdiplus::Color(220, 255, 255, 255), 1.5f);
    Gdiplus::Pen inner(Gdiplus::Color(220, GetRValue(brushColor_), GetGValue(brushColor_), GetBValue(brushColor_)), 1.2f);
    g.DrawEllipse(&outer, pt.x - r - 1.0f, pt.y - r - 1.0f, (r + 1.0f) * 2.0f, (r + 1.0f) * 2.0f);
    g.DrawEllipse(&inner, pt.x - r, pt.y - r, r * 2.0f, r * 2.0f);
}

void CaptureOverlay::OnPaint() {
    PAINTSTRUCT ps{};
    HDC paintDC = BeginPaint(hwnd_, &ps);
    if (!paintDC || !backDC_ || !screen_.Valid()) {
        EndPaint(hwnd_, &ps);
        return;
    }

    // 1. Dimmed full-screen background
    BitBlt(backDC_, 0, 0, screen_.width, screen_.height, dimDC_, 0, 0, SRCCOPY);

    // 2. Active un-dimmed cutout region
    RECT activeRect = (state_ == State::Hovering) ? hoverRect_ : selRect_;
    int aw = activeRect.right - activeRect.left;
    int ah = activeRect.bottom - activeRect.top;
    if (aw > 0 && ah > 0) {
        BitBlt(backDC_, activeRect.left, activeRect.top, aw, ah,
               origDC_, activeRect.left, activeRect.top, SRCCOPY);
    }

    // 3. Vector overlays (strokes, border, handles, dimensions, magnifier, toolbar)
    {
        Gdiplus::Graphics g(backDC_);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

        UINT cursorDpi = GetDpiAtLocal(cursorLocal_);
        if (aw > 0 && ah > 0) {
            PaintStrokes(g, activeRect);
            UINT selDpi = GetDpiAtLocal(POINT{ activeRect.left, activeRect.top });
            bool showHandles = (state_ == State::Selected || state_ == State::Moving || state_ == State::Resizing);
            PaintSelectionChrome(g, activeRect, showHandles, selDpi);
            PaintDimensionBadge(g, activeRect, selDpi);
        }

        if (state_ == State::Selected || state_ == State::Drawing) {
            UINT barDpi = GetDpiAtLocal(POINT{ (mainBarRect_.left + mainBarRect_.right) / 2, mainBarRect_.top });
            PaintToolbar(g, barDpi);
            PaintBrushCursorPreview(g, cursorLocal_, cursorDpi);
        }

        if (state_ == State::Hovering || state_ == State::DraggingNew || state_ == State::Resizing) {
            PaintMagnifier(g, backDC_, cursorLocal_, cursorDpi);
        }
    }

    // 4. Present backbuffer cleanly in one blit
    BitBlt(paintDC, 0, 0, screen_.width, screen_.height, backDC_, 0, 0, SRCCOPY);
    EndPaint(hwnd_, &ps);
}

} // namespace dc
