#include "record_session.h"
#include "wgc_source.h"
#include "mf_encoder.h"
#include "../../common/path_util.h"
#include <shlobj.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace dc {

namespace {

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring GetFallbackVideosDir() {
    PWSTR vids = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &vids)) && vids) {
        std::wstring dir = JoinPath(vids, L"DCscreenshot");
        CoTaskMemFree(vids);
        if (EnsureDirectoryExists(dir) && IsDirectoryWritable(dir)) return dir;
    }
    return GetFallbackPicturesDir();
}

std::wstring BuildUniqueMp4Path(const std::wstring& dir) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t base[64]{};
    swprintf_s(base, L"Record_%04d%02d%02d_%02d%02d%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::wstring candidate = JoinPath(dir, std::wstring(base) + L".mp4");
    if (!FileExists(candidate)) return candidate;

    for (int i = 1; i <= 999; ++i) {
        wchar_t suffix[16]{};
        swprintf_s(suffix, L"_%02d", i);
        candidate = JoinPath(dir, std::wstring(base) + suffix + L".mp4");
        if (!FileExists(candidate)) return candidate;
    }

    static volatile LONG s_seq = 0;
    wchar_t suffix[48]{};
    swprintf_s(suffix, L"_%llu_%ld", GetTickCount64(), InterlockedIncrement(&s_seq));
    return JoinPath(dir, std::wstring(base) + suffix + L".mp4");
}

inline LONGLONG QpcTicksTo100ns(LONGLONG ticks, LONGLONG freq) {
    if (freq <= 0 || ticks <= 0) return 0;
    return (ticks / freq) * 10000000LL + ((ticks % freq) * 10000000LL) / freq;
}

inline LONGLONG QpcTicksToMs(LONGLONG ticks, LONGLONG freq) {
    if (freq <= 0 || ticks <= 0) return 0;
    return (ticks / freq) * 1000LL + ((ticks % freq) * 1000LL) / freq;
}

} // namespace

// Ref-counted shared worker state (BUG-03): guarantees zero UAF, zero invalid handles,
// and synchronized initError even if Start() or CompleteStopAndJoin() ever hits a driver timeout.
struct RecordSession::WorkerState {
    uint64_t sessionId = 0;
    HWND notifyHwnd = nullptr;
    UINT doneMsg = 0;
    RecordStartParams params{};
    AppConfig cfg{};

    HANDLE stopEvent = nullptr;
    HANDLE initReadyEvent = nullptr;
    CRITICAL_SECTION initCs{};
    bool initCsReady = false;
    bool initOk = false;
    std::wstring initError;

    mutable volatile LONG pausedFlag = 0;
    mutable volatile LONG64 elapsedMs = 0;

    WorkerState() {
        InitializeCriticalSection(&initCs);
        initCsReady = true;
    }

    ~WorkerState() {
        if (stopEvent) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
        if (initReadyEvent) {
            CloseHandle(initReadyEvent);
            initReadyEvent = nullptr;
        }
        if (initCsReady) {
            DeleteCriticalSection(&initCs);
            initCsReady = false;
        }
    }

    void SignalInitResult(bool ok, const std::wstring& err) {
        EnterCriticalSection(&initCs);
        initOk = ok;
        initError = err;
        LeaveCriticalSection(&initCs);
        if (initReadyEvent) SetEvent(initReadyEvent);
    }
};

bool CopyFilePathToClipboard(const std::wstring& filePath, HWND ownerHwnd) {
    if (filePath.empty()) return false;
    const size_t strBytes = (filePath.size() + 2) * sizeof(wchar_t); // double-null terminated
    const size_t totalBytes = sizeof(DROPFILES) + strBytes;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
    if (!hMem) return false;

    uint8_t* ptr = static_cast<uint8_t*>(GlobalLock(hMem));
    if (!ptr) {
        GlobalFree(hMem);
        return false;
    }

    auto* df = reinterpret_cast<DROPFILES*>(ptr);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(ptr + sizeof(DROPFILES), filePath.c_str(), (filePath.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(hMem);

    bool opened = false;
    for (int i = 0; i < 6; ++i) {
        if (OpenClipboard(ownerHwnd)) {
            opened = true;
            break;
        }
        Sleep(10);
    }
    if (!opened) {
        GlobalFree(hMem);
        return false;
    }

    if (!EmptyClipboard()) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    if (!SetClipboardData(CF_HDROP, hMem)) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    CloseClipboard();
    return true;
}

RecordSession::~RecordSession() {
    CompleteStopAndJoin(4000);
}

bool RecordSession::IsPaused() const {
    return workerState_ && InterlockedCompareExchange(&workerState_->pausedFlag, 0, 0) != 0;
}

uint64_t RecordSession::ElapsedMs() const {
    if (!workerState_) return 0;
    return static_cast<uint64_t>(InterlockedCompareExchange64(&workerState_->elapsedMs, 0, 0));
}

void RecordSession::OnHudTogglePause(void* ctx) {
    static_cast<RecordSession*>(ctx)->TogglePause();
}

void RecordSession::OnHudStop(void* ctx) {
    static_cast<RecordSession*>(ctx)->RequestStop();
}

uint64_t RecordSession::OnHudElapsedMs(void* ctx) {
    return static_cast<RecordSession*>(ctx)->ElapsedMs();
}

bool RecordSession::OnHudPaused(void* ctx) {
    return static_cast<RecordSession*>(ctx)->IsPaused();
}

bool RecordSession::Start(HINSTANCE hInst, HWND notifyHwnd, UINT doneMsg,
                          const RecordStartParams& params, const AppConfig& cfg,
                          std::wstring& outImmediateError) {
    outImmediateError.clear();
    if (active_) return false;

    CompleteStopAndJoin(2000);

    auto st = std::make_shared<WorkerState>();
    st->sessionId  = ++currentSessionId_;
    st->notifyHwnd = notifyHwnd;
    st->doneMsg    = doneMsg;
    st->params     = params;
    st->cfg        = cfg;
    st->stopEvent      = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    st->initReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!st->stopEvent || !st->initReadyEvent) {
        outImmediateError = L"创建录屏同步对象失败。";
        return false;
    }

    workerState_ = st;

    auto* threadArg = new std::shared_ptr<WorkerState>(st);
    hThread_ = CreateThread(nullptr, 0, WorkerThreadProc, threadArg, 0, nullptr);
    if (!hThread_) {
        delete threadArg;
        workerState_.reset();
        outImmediateError = L"启动录屏工作线程失败。";
        return false;
    }

    // Wait up to 5s for WGC + Media Foundation init so startup errors surface immediately (BUG-03)
    DWORD waitInit = WaitForSingleObject(st->initReadyEvent, 5000);
    if (waitInit != WAIT_OBJECT_0) {
        outImmediateError = L"初始化原生录屏超时，请重试。";
        CompleteStopAndJoin(2000);
        return false;
    }

    bool initOk = false;
    std::wstring initErr;
    EnterCriticalSection(&st->initCs);
    initOk = st->initOk;
    initErr = st->initError;
    LeaveCriticalSection(&st->initCs);

    if (!initOk) {
        outImmediateError = initErr.empty() ? L"启动原生录屏失败。" : initErr;
        CompleteStopAndJoin(2000);
        return false;
    }

    active_ = true;

    RecordHudCallbacks hcbs{};
    hcbs.ctx = this;
    hcbs.onTogglePause  = OnHudTogglePause;
    hcbs.onStop         = OnHudStop;
    hcbs.queryElapsedMs = OnHudElapsedMs;
    hcbs.queryPaused    = OnHudPaused;
    hud_.Show(hInst, params.targetWindow, params.screenRect, hcbs);
    return true;
}

void RecordSession::RequestStop() {
    // BUG-16: Dismiss HUD & red border immediately for snappy user feedback while MP4 finalizes
    hud_.Close();
    if (workerState_ && workerState_->stopEvent) {
        SetEvent(workerState_->stopEvent);
    }
}

void RecordSession::TogglePause() {
    if (!active_ || !workerState_) return;
    LONG cur = InterlockedCompareExchange(&workerState_->pausedFlag, 0, 0);
    InterlockedExchange(&workerState_->pausedFlag, cur ? 0 : 1);
}

void RecordSession::CompleteStopAndJoin(DWORD timeoutMs) {
    hud_.Close();
    if (workerState_ && workerState_->stopEvent) {
        SetEvent(workerState_->stopEvent);
    }
    if (hThread_) {
        // Closing a thread handle after timeout is safe because WorkerState is shared_ptr-owned (BUG-03)
        WaitForSingleObject(hThread_, timeoutMs);
        CloseHandle(hThread_);
        hThread_ = nullptr;
    }
    workerState_.reset();
    active_ = false;
}

DWORD WINAPI RecordSession::WorkerThreadProc(LPVOID param) {
    std::unique_ptr<std::shared_ptr<WorkerState>> arg(static_cast<std::shared_ptr<WorkerState>*>(param));
    if (arg && *arg) {
        RunWorker(*arg);
    }
    return 0;
}

void RecordSession::RunWorker(const std::shared_ptr<WorkerState>& st) {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    WgcSource wgc;
    MfMp4Encoder encoder;
    std::wstring err;

    WgcCaptureConfig wgcCfg{};
    wgcCfg.targetHwnd        = st->params.targetWindow;
    wgcCfg.targetMonitor     = st->params.targetMonitor;
    wgcCfg.cropRectInMonitor = st->params.cropRectInMonitor;
    wgcCfg.captureCursor     = st->cfg.recordCursor;

    // BUG-16: Verify directory is genuinely writable (not read-only Program Files) before starting SinkWriter
    std::wstring targetDir = ResolvePathFromExe(st->cfg.saveDir);
    bool usedFallback = false;
    if (!EnsureDirectoryExists(targetDir) || !IsDirectoryWritable(targetDir)) {
        targetDir = GetFallbackVideosDir();
        usedFallback = true;
    }
    std::wstring outMp4 = BuildUniqueMp4Path(targetDir);

    if (!wgc.Start(wgcCfg, err)) {
        st->SignalInitResult(false, err);
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return;
    }

    int fps = (st->cfg.recordFps >= 50) ? 60 : 30;
    if (!encoder.Start(wgc.Device(), wgc.Context(), outMp4,
                       wgc.InitialOutputWidth(), wgc.InitialOutputHeight(), fps, err)) {
        if (!usedFallback) {
            std::wstring fbDir = GetFallbackVideosDir();
            outMp4 = BuildUniqueMp4Path(fbDir);
            usedFallback = true;
            if (!encoder.Start(wgc.Device(), wgc.Context(), outMp4,
                               wgc.InitialOutputWidth(), wgc.InitialOutputHeight(), fps, err)) {
                wgc.Stop();
                st->SignalInitResult(false, err);
                if (SUCCEEDED(hrCom)) CoUninitialize();
                return;
            }
        } else {
            wgc.Stop();
            st->SignalInitResult(false, err);
            if (SUCCEEDED(hrCom)) CoUninitialize();
            return;
        }
    }

    st->SignalInitResult(true, L"");

    // Capture pacing is latency-sensitive: keep the worker ahead of normal-priority background work
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    // High-resolution kernel waitable timer (zero winmm.dll dependency)
    HANDLE hTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!hTimer) {
        hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    const LONGLONG frameDuration100ns = 10000000LL / fps;
    const LONGLONG twoFramesTicks = (qpcFreq.QuadPart * 2) / fps;

    // BUG-02: Anchor video PTS and HUD elapsedMs to real unpaused QPC wall-clock time
    // so frame drops NEVER turn the MP4 into a fast-forward time-lapse or desync the timer!
    // The timeline origin (segmentStartQpc) is re-anchored when the very first frame is encoded.
    LONGLONG accumActiveQpc = 0;
    LARGE_INTEGER segmentStartQpc{};
    LARGE_INTEGER paceBaseQpc{};
    QueryPerformanceCounter(&segmentStartQpc);
    paceBaseQpc = segmentStartQpc;

    WgcFrameInfo frameInfo{};
    bool autoStoppedByWindowClose = false;
    uint64_t paceStep = 0;
    bool wasPaused = false;
    LONGLONG lastPts100ns = -1;
    uint64_t encodedFrames = 0;
    bool writeFailed = false;
    // Set when WGC delivered new content that has not been encoded yet (e.g. frames drained while paused),
    // so the encoder never reuses a stale cached NV12 surface after resume.
    bool contentDirty = false;

    // Note: there is no fixed "first frame" deadline any more. Minimized / occluded windows deliver no WGC
    // frames until restored; the loop simply keeps waiting instead of aborting the session after 600ms
    // while the HUD is still on screen.
    while (WaitForSingleObject(st->stopEvent, 0) != WAIT_OBJECT_0) {
        if (InterlockedCompareExchange(&st->pausedFlag, 0, 0) != 0) {
            if (!wasPaused) {
                if (encodedFrames > 0) {
                    LARGE_INTEGER pauseQpc{};
                    QueryPerformanceCounter(&pauseQpc);
                    accumActiveQpc += std::max<LONGLONG>(0, pauseQpc.QuadPart - segmentStartQpc.QuadPart);
                    InterlockedExchange64(&st->elapsedMs, QpcTicksToMs(accumActiveQpc, qpcFreq.QuadPart));
                }
                wasPaused = true;
            }
            // Keep draining the WGC frame pool while paused: otherwise the 2-buffer pool fills with frames
            // from the moment of pausing and the first frames after resume show stale content.
            // AcquireLatestFrame also reports target closure (BUG-15: auto-stop even while paused).
            if (wgc.AcquireLatestFrame(frameInfo)) {
                if (frameInfo.hasNewFrame) contentDirty = true;
            } else if (frameInfo.windowClosed) {
                autoStoppedByWindowClose = true;
                break;
            }
            if (WaitForSingleObject(st->stopEvent, 40) == WAIT_OBJECT_0) break;
            continue;
        }

        if (wasPaused) {
            QueryPerformanceCounter(&segmentStartQpc);
            paceBaseQpc = segmentStartQpc;
            paceStep = 0;
            wasPaused = false;
        }

        const bool frameReady = wgc.AcquireLatestFrame(frameInfo);
        if (!frameReady && frameInfo.windowClosed) {
            autoStoppedByWindowClose = true;
            break;
        }

        if (frameReady) {
            LARGE_INTEGER frameQpc{};
            QueryPerformanceCounter(&frameQpc);
            if (encodedFrames == 0) {
                // Start the video timeline exactly at the first delivered frame
                segmentStartQpc = frameQpc;
                paceBaseQpc = frameQpc;
                paceStep = 0;
                accumActiveQpc = 0;
            }
            LONGLONG activeQpc = accumActiveQpc + std::max<LONGLONG>(0, frameQpc.QuadPart - segmentStartQpc.QuadPart);
            LONGLONG pts100ns = (encodedFrames == 0) ? 0 : QpcTicksTo100ns(activeQpc, qpcFreq.QuadPart);
            const bool newContent = frameInfo.hasNewFrame || contentDirty;

            // When the pacer is catching up after a slow iteration, don't emit near-zero-duration duplicate
            // frames of unchanged content; they cost encoder time and add nothing visually.
            const bool redundantDuplicate = !newContent && lastPts100ns >= 0 &&
                                            (pts100ns - lastPts100ns) < frameDuration100ns / 2;

            if (!redundantDuplicate) {
                if (lastPts100ns >= 0 && pts100ns <= lastPts100ns) {
                    pts100ns = lastPts100ns + 10000; // >= 1ms strictly monotonic PTS
                }

                if (encoder.WriteFrame(frameInfo.texture, frameInfo.texWidth, frameInfo.texHeight,
                                       frameInfo.sourceCrop, newContent, pts100ns, frameDuration100ns)) {
                    lastPts100ns = pts100ns;
                    ++encodedFrames;
                    contentDirty = false;
                    InterlockedExchange64(&st->elapsedMs, QpcTicksToMs(activeQpc, qpcFreq.QuadPart));
                } else {
                    writeFailed = true;
                    break;
                }
            }
        }

        // Exact rational frame pacing (zero fractional tick truncation drift)
        ++paceStep;
        LONGLONG nextDueTicks = paceBaseQpc.QuadPart +
            static_cast<LONGLONG>((paceStep * static_cast<uint64_t>(qpcFreq.QuadPart)) / static_cast<uint64_t>(fps));
        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        LONGLONG remainTicks = nextDueTicks - nowQpc.QuadPart;

        if (remainTicks <= 0) {
            if (-remainTicks > twoFramesTicks) {
                // Only re-anchor sleep pacer, NEVER accumActiveQpc (keeps PTS true wall-clock!)
                paceBaseQpc = nowQpc;
                paceStep = 0;
            }
            continue;
        }

        if (hTimer) {
            LARGE_INTEGER due100ns{};
            due100ns.QuadPart = -QpcTicksTo100ns(remainTicks, qpcFreq.QuadPart);
            if (due100ns.QuadPart < -500) {
                SetWaitableTimer(hTimer, &due100ns, 0, nullptr, nullptr, FALSE);
                HANDLE waitHandles[2] = { st->stopEvent, hTimer };
                if (WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    break;
                }
            }
        } else {
            DWORD ms = static_cast<DWORD>(QpcTicksToMs(remainTicks, qpcFreq.QuadPart));
            if (ms > 0 && WaitForSingleObject(st->stopEvent, ms) == WAIT_OBJECT_0) break;
        }
    }

    if (hTimer) CloseHandle(hTimer);

    bool hwAccel = encoder.IsHardwareAccelerated();
    bool finOk = (encodedFrames > 0) && encoder.Finalize();
    if (!finOk) {
        // Release the SinkWriter (and its file handle) BEFORE deleting, otherwise DeleteFileW fails with a
        // sharing violation and an empty / unplayable MP4 is left behind when no frame was recorded.
        encoder.Abort();
    }
    wgc.Stop();

    if (!finOk) {
        DeleteFileW(outMp4.c_str());
    }

    uint64_t totalDurMs = 0;
    if (lastPts100ns >= 0) {
        totalDurMs = static_cast<uint64_t>((lastPts100ns + frameDuration100ns) / 10000LL);
    }

    auto* res = new RecordResult{};
    res->ok = finOk;
    res->usedFallbackDir = usedFallback;
    res->windowClosedAutoStop = autoStoppedByWindowClose;
    res->hwEncoded = hwAccel;
    res->durationMs = totalDurMs;
    res->frameCount = encodedFrames;
    if (finOk) {
        res->savedPath = outMp4;
    } else {
        res->errorMessage = writeFailed ? L"视频帧编码失败，录屏已中止。" : L"未录到有效画面，已取消保存。";
    }

    // BUG-03: Tag WM_APP_RECORD_DONE wParam with sessionId so stale completions never stop a newer session
    if (st->notifyHwnd && IsWindow(st->notifyHwnd)) {
        if (!PostMessageW(st->notifyHwnd, st->doneMsg,
                          static_cast<WPARAM>(st->sessionId),
                          reinterpret_cast<LPARAM>(res))) {
            delete res;
        }
    } else {
        delete res;
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
}

} // namespace dc
