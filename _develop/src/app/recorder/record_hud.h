#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>

namespace dc {

struct RecordHudCallbacks {
    void* ctx = nullptr;
    void (*onTogglePause)(void* ctx) = nullptr;
    void (*onStop)(void* ctx) = nullptr;
    uint64_t (*queryElapsedMs)(void* ctx) = nullptr;
    bool (*queryPaused)(void* ctx) = nullptr;
};

// Click-through 4-strip recording border (0-byte DIB, atomic DeferWindowPos) + compact floating control pill.
// All windows set WDA_EXCLUDEFROMCAPTURE (Win10 2004+) so none ever enter the recorded MP4.
class RecordHud {
public:
    RecordHud() = default;
    ~RecordHud();

    RecordHud(const RecordHud&) = delete;
    RecordHud& operator=(const RecordHud&) = delete;

    bool Show(HINSTANCE hInst, HWND targetWindow, const RECT& initialScreenRect, const RecordHudCallbacks& cbs);
    void Close();
    void RefreshNow();

private:
    enum class HudButton {
        None,
        PauseResume,
        Stop
    };

    struct HudGdiCache;

    static LRESULT CALLBACK BorderWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK HudStaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HudWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void UpdateBorderVisual(const RECT& targetScreenRect, bool paused, bool colorChanged);
    void SetBorderVisible(bool visible);
    void EnsureHudResources();
    void ReleaseHudResources();
    void UpdateHudVisual(bool force = false);
    void SyncTargetWindowBorder();
    HudButton HitTestHud(POINT clientPt) const;

    HINSTANCE hInst_ = nullptr;
    HWND targetWindow_ = nullptr;
    HWND borderEdges_[4]{}; // 0=Top, 1=Bottom, 2=Left, 3=Right (PERF-01)
    HWND hudHwnd_ = nullptr;
    RecordHudCallbacks cbs_{};

    RECT currentTargetRect_{};
    bool lastPaused_ = false;
    bool borderVisible_ = false;
    bool borderExcludedFromCapture_ = false;

    UINT hudDpi_ = 96;
    int hudW_ = 0;
    int hudH_ = 0;
    RECT pauseBtnRect_{};
    RECT stopBtnRect_{};
    HudButton hoverBtn_ = HudButton::None;

    // PERF-05: Cached small HUD DIB + GDI+ Font + dirty-state tracking
    HudGdiCache* hudCache_ = nullptr;
    uint64_t lastRenderedSec_ = UINT64_MAX;
    bool lastRenderedDotBright_ = false;
    bool lastRenderedPaused_ = false;
    HudButton lastRenderedHover_ = HudButton::None;

    bool draggingHud_ = false;
    POINT dragOffset_{};

    static constexpr UINT_PTR kTimerHudTick = 301;
    static constexpr UINT_PTR kTimerBorderFollow = 302;
};

} // namespace dc
