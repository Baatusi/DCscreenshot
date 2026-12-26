#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <functional>
#include <string>
#include <vector>
#include "capture.h"
#include "config.h"
#include "image_io.h"
#include "uia_scanner.h"
#include "window_detect.h"

namespace dc {

class CaptureOverlay {
public:
    using FinishCallback = std::function<void(bool confirmed, const ExportResult& result, COLORREF brushColor, int brushSizeIndex)>;

    CaptureOverlay() = default;
    ~CaptureOverlay();

    bool Start(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg, FinishCallback onFinish);
    void Cancel();
    bool IsActive() const { return hwnd_ != nullptr && IsWindow(hwnd_); }

private:
    enum class State {
        Hovering,
        DraggingNew,
        Selected,
        Moving,
        Resizing,
        Drawing
    };

    enum class HitZone {
        None,
        ToolbarBtn,
        HandleNW, HandleN, HandleNE,
        HandleW,           HandleE,
        HandleSW, HandleS, HandleSE,
        InsideSel
    };

    enum class ToolAction {
        None,
        BrushToggle,
        Undo,
        Cancel,
        Confirm,
        Size0, Size1, Size2,
        Color0, Color1, Color2, Color3, Color4, Color5
    };

    struct ToolButton {
        RECT rect{};
        ToolAction action = ToolAction::None;
        COLORREF color = 0;
        int sizeIdx = 0;
    };

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void Cleanup();
    void ConfirmAndExport();
    void UpdateToolbarLayout();
    RECT GetMonitorRectLocal(POINT localPt) const;
    UINT GetDpiAtLocal(POINT localPt) const;
    HitZone HitTest(POINT pt, ToolAction* outAction = nullptr) const;
    void HandleToolAction(ToolAction action);

    void OnPaint();
    void PaintStrokes(Gdiplus::Graphics& g, const RECT& clipRect);
    void PaintSelectionChrome(Gdiplus::Graphics& g, const RECT& r, bool showHandles, UINT dpi);
    void PaintDimensionBadge(Gdiplus::Graphics& g, const RECT& r, UINT dpi);
    void PaintMagnifier(Gdiplus::Graphics& g, HDC dstDC, POINT pt, UINT dpi);
    void PaintToolbar(Gdiplus::Graphics& g, UINT dpi);
    void PaintBrushCursorPreview(Gdiplus::Graphics& g, POINT pt, UINT dpi);

    void OnLButtonDown(POINT pt);
    void OnLButtonUp(POINT pt);
    void OnLButtonDblClk(POINT pt);
    void OnRButtonUp(POINT pt);
    void OnMouseMove(POINT pt);
    void OnMouseWheel(int delta);
    void OnKeyDown(WPARAM vk);
    void OnUiaResultsReady();
    void UpdateHoverTarget(POINT pt, bool resetLevelIfWindowChanged, bool requestUia = true);
    void UpdateCursor(POINT pt);

    RECT NormalizeClamped(POINT a, POINT b) const;
    float CurrentBrushWidthPx(UINT dpi) const;

    HINSTANCE hInst_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    HWND hwnd_ = nullptr;
    AppConfig cfg_{};
    FinishCallback onFinish_;

    CapturedScreen screen_;
    WindowDetector detector_;
    UiaScanner uiaScanner_;

    // Cached offscreen GDI DCs for zero-flicker 120fps+ compositing
    HDC origDC_ = nullptr;
    HGDIOBJ origOld_ = nullptr;
    HDC dimDC_ = nullptr;
    HGDIOBJ dimOld_ = nullptr;
    HDC backDC_ = nullptr;
    HBITMAP backBmp_ = nullptr;
    HGDIOBJ backOld_ = nullptr;

    State state_ = State::Hovering;
    POINT cursorLocal_{};
    POINT dragStart_{};
    RECT hoverRect_{};
    int hoverWindowId_ = -2;
    int hoverLevel_ = 0;
    int hoverLevelCount_ = 1;
    bool hoverManualOverride_ = false;
    POINT hoverOverrideAnchor_{};
    RECT selRect_{};
    RECT dragOrigSel_{};
    HitZone activeResizeZone_ = HitZone::None;
    bool movedEnoughForDrag_ = false;

    // Brush state
    bool brushMode_ = false;
    COLORREF brushColor_ = RGB(255, 59, 48);
    int brushSizeIndex_ = 1; // 0=thin, 1=medium, 2=thick
    std::vector<BrushStroke> strokes_;
    BrushStroke currentStroke_;

    // Toolbar layout (recomputed whenever selRect_ or brushMode_ changes)
    RECT mainBarRect_{};
    RECT subBarRect_{};
    std::vector<ToolButton> toolButtons_;
    ToolAction hoverAction_ = ToolAction::None;

    // Transient feedback text (e.g. when pressing C to copy hex color)
    std::wstring flashText_;
    DWORD flashUntilTick_ = 0;

    static constexpr COLORREF kPaletteColors[6] = {
        RGB(255, 59, 48),   // Vivid Red
        RGB(255, 204, 0),   // Warm Yellow
        RGB(52, 199, 89),   // Emerald Green
        RGB(0, 122, 255),   // Sky Blue
        RGB(255, 255, 255), // White
        RGB(28, 28, 30)     // Charcoal Black
    };
};

} // namespace dc
