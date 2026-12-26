#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dc {

struct UiaScanResult {
    int windowId = -1;
    std::vector<RECT> localRects; // Clipped to parent window, local to overlay coords
};

// Lightweight on-demand MTA worker for Windows UI Automation component discovery.
// Created ONLY while the capture overlay is active and fully destroyed when capture ends
// so background tray RAM and CPU remain strictly zero.
class UiaScanner {
public:
    UiaScanner() = default;
    ~UiaScanner();

    UiaScanner(const UiaScanner&) = delete;
    UiaScanner& operator=(const UiaScanner&) = delete;

    void Start(HWND notifyHwnd, UINT notifyMsg, int originX, int originY);
    void Stop();

    // Non-blocking latest-wins request from UI thread on mouse move
    void RequestScanAt(int windowId, HWND targetHwnd, const RECT& winScreenRect, POINT screenPt, UINT dpi);

    // Pop finished scan results on UI thread when notifyMsg arrives
    std::vector<UiaScanResult> TakeResults();

private:
    struct PendingRequest {
        int windowId = -1;
        HWND targetHwnd = nullptr;
        RECT winScreenRect{};
        POINT screenPt{};
        UINT dpi = 96;
        bool valid = false;
    };

    void WorkerLoop();

    HWND notifyHwnd_ = nullptr;
    UINT notifyMsg_ = 0;
    int originX_ = 0;
    int originY_ = 0;

    std::atomic<bool> stopFlag_{ false };
    std::thread worker_;

    std::mutex reqMutex_;
    std::condition_variable reqCv_;
    PendingRequest pending_{};

    std::mutex resMutex_;
    std::vector<UiaScanResult> results_;

    // Deduplicate redundant queries for the same window/spot within a capture session
    std::mutex cacheMutex_;
    std::unordered_set<HWND> emptyUiaWindows_;
    std::unordered_map<HWND, std::vector<POINT>> scannedSpots_;
};

} // namespace dc
