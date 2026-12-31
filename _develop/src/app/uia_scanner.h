#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vector>

namespace dc {

struct UiaScanResult {
    int windowId = -1;
    std::vector<RECT> localRects; // Clipped to parent window, local to overlay coords
};

// Lightweight on-demand MTA worker for Windows UI Automation component discovery.
// Uses pure Win32 synchronization (CreateThread + SRWLOCK + CONDITION_VARIABLE, S1),
// short IUIAutomation2 transaction timeouts, and ref-counted safe detach on Stop() (B5)
// so Esc / Confirm NEVER blocks on an unresponsive third-party application.
class UiaScanner {
public:
    UiaScanner() = default;
    ~UiaScanner();

    UiaScanner(const UiaScanner&) = delete;
    UiaScanner& operator=(const UiaScanner&) = delete;

    void Start(HWND notifyHwnd, UINT notifyMsg, int originX, int originY);
    void Stop();

    void RequestScanAt(int windowId, HWND targetHwnd, const RECT& winScreenRect, POINT screenPt, UINT dpi);
    std::vector<UiaScanResult> TakeResults();

private:
    struct SharedState;
    static void ReleaseState(SharedState* st);
    static DWORD WINAPI WorkerThreadProc(LPVOID param);

    SharedState* state_ = nullptr;
    HANDLE hThread_ = nullptr;
};

} // namespace dc
