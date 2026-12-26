#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vector>

namespace dc {

struct DetectedWindow {
    HWND hwnd = nullptr;
    RECT screenRect{};           // Physical screen coordinates (for UIA clipping)
    RECT rect{};                 // Local to overlay (0..virtualW, 0..virtualH)
    bool skipUia = false;        // True for classic Explorer where Win32 children already separate header/body cleanly
    std::vector<RECT> children;  // Meaningful content child HWND + UIA rects, local to overlay
};

struct WindowHitResult {
    int windowId = -1;           // Index of frontmost top-level window (-1 = desktop monitor)
    int defaultLevel = 0;        // Smart hybrid default: 0 = whole window (top header / rim), last = inner component (body)
    std::vector<RECT> rects;     // Index 0 = whole application window, 1..N = nested sub-regions (largest -> smallest)
};

class WindowDetector {
public:
    void Snapshot(int originX, int originY, int width, int height);
    WindowHitResult HitTestHierarchyLocal(POINT localPt) const;
    RECT HitTestLocal(POINT localPt) const;

    bool GetWindowForUia(int windowId, HWND& outHwnd, RECT& outScreenRect) const;
    bool MergeUiaRects(int windowId, const std::vector<RECT>& localRects);

private:
    int originX_ = 0;
    int originY_ = 0;
    int width_ = 0;
    int height_ = 0;
    std::vector<DetectedWindow> windows_;
};

} // namespace dc
