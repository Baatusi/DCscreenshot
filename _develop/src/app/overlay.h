#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "../common/dpi.h"
#include "capture.h"
#include "config.h"
#include "image_io.h"
#include "uia_scanner.h"
#include "window_detect.h"

namespace dc {

using OverlayFinishFn = void(*)(void* ctx, bool confirmed, bool asyncSaveStarted,
                                const ExportResult& immediateResult,
                                COLORREF brushColor, int brushSizeIndex);

struct RecordSelectResult {
    bool confirmed = false;
    HWND targetWindow = nullptr;
    HMONITOR targetMonitor = nullptr;
    RECT screenRect{};
    RECT cropRectInMonitor{};
};

using RecordSelectFinishFn = void(*)(void* ctx, const RecordSelectResult& result);

class CaptureOverlay {
public:
    CaptureOverlay() = default;
    ~CaptureOverlay();

    bool Start(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
               OverlayFinishFn onFinish, void* finishCtx,
               bool excludeFromCapture = false);
    bool StartForRecord(HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
                        RecordSelectFinishFn onFinish, void* finishCtx,
                        bool excludeFromCapture = false);
    void Cancel();
    bool IsActive() const { return hwnd_ != nullptr && IsWindow(hwnd_); }
    bool IsRecordSelectMode() const { return hwnd_ != nullptr && IsWindow(hwnd_) && mode_ == OverlayMode::RecordSelect; }

private:
    enum class OverlayMode {
        Screenshot,
        RecordSelect
    };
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

    struct DpiFontSet {
        UINT dpi = 96;
        std::unique_ptr<Gdiplus::Font> badgeFont;
        std::unique_ptr<Gdiplus::Font> magFont;
    };

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool StartInternal(OverlayMode mode, HINSTANCE hInst, HWND ownerHwnd, const AppConfig& cfg,
                       OverlayFinishFn onShotFinish, RecordSelectFinishFn onRecFinish, void* finishCtx,
                       bool excludeFromCapture);
    void Cleanup();
    void ConfirmAndExport();
    void UpdateToolbarLayout();
    RECT NormalizeClampedToRect(POINT a, POINT b, const RECT& bounds) const;
    std::wstring FormatBadgeText(const RECT& r) const;

    RECT GetMonitorRectLocal(POINT localPt) const { return monitors_.GetMonitorRectLocal(localPt); }
    UINT GetDpiAtLocal(POINT localPt) const { return monitors_.GetDpiAtLocal(localPt); }
    const DpiFontSet& GetFontsForDpi(UINT dpi);

    HitZone HitTest(POINT pt, ToolAction* outAction = nullptr) const;
    void HandleToolAction(ToolAction action);

    // Dirty-rectangle invalidation helpers (P1)
    RECT CurrentActiveRect() const;
    SIZE MeasureBadgeBox(const std::wstring& text, UINT dpi) const;
    RECT ComputeBadgeRect(const RECT& activeRect) const;
    RECT ComputeMagnifierRect(POINT pt) const;
    RECT ComputeBrushCursorRect(POINT pt) const;
    void InvalidateRectClamped(const RECT& r, int inflatePx = 0);
    void InvalidateBorderStrips(const RECT& r, int pad);
    void InvalidateActiveRectDiff(const RECT& oldR, const RECT& newR, int borderPad);
    void InvalidateDirtyOverlay(bool forceToolbar = false);

    // Stroke raster cache helpers (P7)
    void InvalidateStrokeCache();
    void EnsureStrokeCacheBuilt();
    void RasterizeStrokeToCache(const BrushStroke& stroke);
    static void DrawStrokeOnGraphics(Gdiplus::Graphics& g, const BrushStroke& s);

    void OnPaint();
    void RenderDirtyRegion(const RECT& dirty);
    void FillBackbufferDirty(const RECT& dirty, const RECT& activeRect);
    void PaintStrokes(Gdiplus::Graphics& g, const RECT& activeRect, const RECT& dirty);
    void PaintSelectionChrome(Gdiplus::Graphics& g, const RECT& r, bool showHandles, UINT dpi);
    void PaintDimensionBadge(Gdiplus::Graphics& g, const RECT& r, const RECT& badgeRect, UINT dpi);
    void PaintMagnifier(Gdiplus::Graphics& g, POINT pt, const RECT& magRect, const RECT& dirtyClip, UINT dpi);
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
    OverlayMode mode_ = OverlayMode::Screenshot;
    AppConfig cfg_{};
    OverlayFinishFn onFinish_ = nullptr;
    RecordSelectFinishFn onRecordFinish_ = nullptr;
    void* finishCtx_ = nullptr;
    HWND selectedRecordHwnd_ = nullptr;
    RECT recordDragMonitorBounds_{};

    CapturedScreen screen_;
    MonitorCache monitors_;
    WindowDetector detector_;
    UiaScanner uiaScanner_;

    // Offscreen backbuffer DIBSection (S3: eliminates separate dimmed full-screen bitmap, saves 1/3 RAM!)
    HDC origDC_ = nullptr;
    HGDIOBJ origOld_ = nullptr;
    HDC backDC_ = nullptr;
    HBITMAP backBmp_ = nullptr;
    HGDIOBJ backOld_ = nullptr;
    uint32_t* backPixels_ = nullptr;

    // Cached GDI+ text resources (P6)
    std::unique_ptr<Gdiplus::FontFamily> uiFontFamily_;
    std::unique_ptr<Gdiplus::StringFormat> noWrapFormat_;
    std::vector<DpiFontSet> fontCache_;

    State state_ = State::Hovering;
    bool releasingCapture_ = false; // B11: prevents WM_CAPTURECHANGED double state transition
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

    // Brush state + rasterized committed-stroke layer cache (P7)
    bool brushMode_ = false;
    COLORREF brushColor_ = RGB(255, 59, 48);
    int brushSizeIndex_ = 1;
    std::vector<BrushStroke> strokes_;
    BrushStroke currentStroke_;
    std::unique_ptr<Gdiplus::Bitmap> strokeCacheBmp_;
    RECT strokeCacheRect_{};
    bool strokeCacheDirty_ = true;

    // Toolbar layout
    RECT mainBarRect_{};
    RECT subBarRect_{};
    std::vector<ToolButton> toolButtons_;
    ToolAction hoverAction_ = ToolAction::None;

    // Previous invalidated/committed bounding rects for invariant-locked dirty-rect invalidation (P1)
    RECT prevActiveRect_{};
    bool prevShowHandles_ = false;
    RECT prevBadgeRect_{};
    std::wstring prevBadgeText_;
    RECT prevMagRect_{};
    RECT prevMainBarRect_{};
    RECT prevSubBarRect_{};
    RECT prevBrushCursorRect_{};
    bool initialFullPaintDone_ = false;

    mutable std::wstring cachedBadgeMeasureText_;
    mutable UINT cachedBadgeMeasureDpi_ = 0;
    mutable SIZE cachedBadgeMeasureSize_{};

    // Transient feedback text (e.g. pressing C to copy hex color)
    std::wstring flashText_;
    DWORD flashUntilTick_ = 0;

    static constexpr UINT_PTR kTimerFlashExpire = 201;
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
