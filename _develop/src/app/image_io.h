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

// Immediately copies to clipboard on UI thread (if enabled), and dispatches PNG/JPG disk
// encoding asynchronously to a worker thread so the UI/hotkey stays 100% responsive (B9).
// When async disk save finishes, posts notifyMsg to notifyHwnd with lParam = new ExportResult*
// (receiver must delete it). Returns true if an async save was scheduled.
bool ExportScreenshotAsync(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes,
    const AppConfig& cfg,
    HWND ownerHwnd,
    HWND notifyHwnd,
    UINT notifyMsg,
    ExportResult& outImmediate);

// Wait briefly on app shutdown so any in-flight background PNG/JPG write finishes cleanly.
void WaitForPendingSaves(DWORD timeoutMs = 4000);

} // namespace dc
