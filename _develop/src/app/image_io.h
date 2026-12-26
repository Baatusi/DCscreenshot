#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <memory>
#include <string>
#include <vector>
#include "capture.h"
#include "config.h"

namespace dc {

struct BrushStroke {
    std::vector<POINT> points; // Coordinates local to overlay (0..virtualW, 0..virtualH)
    COLORREF color = RGB(255, 59, 48);
    float width = 4.0f;        // Physical pixels
};

struct ExportResult {
    bool savedFile = false;
    bool usedFallbackDir = false;
    std::wstring savedPath;
    bool copiedClipboard = false;
};

std::unique_ptr<Gdiplus::Bitmap> BuildFinalBitmap(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes);

ExportResult ExportScreenshot(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes,
    const AppConfig& cfg,
    HWND ownerHwnd);

} // namespace dc
