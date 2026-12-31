#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
#include "../config.h"
#include "record_hud.h"

namespace dc {

struct RecordStartParams {
    HWND targetWindow = nullptr;   // Non-null -> WGC CreateForWindow; null -> WGC CreateForMonitor crop
    HMONITOR targetMonitor = nullptr;
    RECT screenRect{};             // Visual screen bounds (used for HUD border & monitor crop calc)
    RECT cropRectInMonitor{};      // Local to targetMonitor when targetWindow == nullptr
};

struct RecordResult {
    bool ok = false;
    bool usedFallbackDir = false;
    bool windowClosedAutoStop = false;
    bool hwEncoded = false;
    uint64_t durationMs = 0;
    uint64_t frameCount = 0;
    std::wstring savedPath;
    std::wstring errorMessage;
};

// Coordinates WGC capture + Media Foundation H.264 MP4 encoding on a dedicated paced worker thread
// together with the click-through RecordHud on the UI thread.
class RecordSession {
public:
    RecordSession() = default;
    ~RecordSession();

    RecordSession(const RecordSession&) = delete;
    RecordSession& operator=(const RecordSession&) = delete;

    bool Start(HINSTANCE hInst, HWND notifyHwnd, UINT doneMsg,
               const RecordStartParams& params, const AppConfig& cfg,
               std::wstring& outImmediateError);

    void RequestStop();
    void TogglePause();
    void CompleteStopAndJoin(DWORD timeoutMs = 6000);

    bool IsRecording() const { return active_; }
    bool IsPaused() const;
    uint64_t ElapsedMs() const;
    uint64_t CurrentSessionId() const { return currentSessionId_; }

private:
    struct WorkerState;

    static DWORD WINAPI WorkerThreadProc(LPVOID param);
    static void OnHudTogglePause(void* ctx);
    static void OnHudStop(void* ctx);
    static uint64_t OnHudElapsedMs(void* ctx);
    static bool OnHudPaused(void* ctx);

    static void RunWorker(const std::shared_ptr<WorkerState>& st);

    RecordHud hud_;
    std::shared_ptr<WorkerState> workerState_;
    HANDLE hThread_ = nullptr;
    uint64_t currentSessionId_ = 0;
    bool active_ = false;
};

// Copies a file path to the Windows clipboard as CF_HDROP so Ctrl+V sends the MP4 in WeChat/QQ/Explorer
bool CopyFilePathToClipboard(const std::wstring& filePath, HWND ownerHwnd);

} // namespace dc
