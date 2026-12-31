#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vector>
#include "../common/dpi.h"

namespace dc {

struct DetectedWindow {
    HWND hwnd = nullptr;
    RECT screenRect{};           // Physical screen coordinates (for UIA clipping & lazy child enum)
    RECT rect{};                 // Local to overlay (0..virtualW, 0..virtualH)
    bool skipUia = false;        // True for classic Explorer where Win32 children separate header/body cleanly
    bool childrenLoaded = false; // P5: lazily populated on first hover
    std::vector<RECT> children;  // Pre-sorted descending by area, deduplicated, local to overlay
};

struct WindowHitResult {
    int windowId = -1;           // Index of frontmost top-level window (-1 = desktop monitor)
    int defaultLevel = 0;        // Hybrid default: 0 = whole window (top header / rim), last = inner component
    std::vector<RECT> rects;     // Index 0 = whole application window, 1..N = nested sub-regions (largest -> smallest)
};

class WindowDetector {
public:
    void Snapshot(int originX, int originY, int width, int height, const MonitorCache* monitors);
    WindowHitResult HitTestHierarchyLocal(POINT localPt, bool topLevelOnly = false);

    HWND GetWindowHwnd(int windowId) const;
    bool GetWindowForUia(int windowId, HWND& outHwnd, RECT& outScreenRect) const;
    bool MergeUiaRects(int windowId, const std::vector<RECT>& localRects);

private:
    void EnsureChildrenLoaded(DetectedWindow& win);
    static void SortAndDeduplicateChildren(DetectedWindow& win);

    int originX_ = 0;
    int originY_ = 0;
    int width_ = 0;
    int height_ = 0;
    const MonitorCache* monitors_ = nullptr;
    std::vector<DetectedWindow> windows_;
};

} // namespace dc
