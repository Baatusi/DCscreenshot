#include "uia_scanner.h"
#include "../common/dpi.h"
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace dc {

namespace {

struct SrwLockGuard {
    SRWLOCK* lock;
    explicit SrwLockGuard(SRWLOCK* l) : lock(l) { AcquireSRWLockExclusive(lock); }
    ~SrwLockGuard() { ReleaseSRWLockExclusive(lock); }
};

bool IsMeaningfulUiaControl(CONTROLTYPEID ct) {
    if (ct == UIA_TextControlTypeId ||
        ct == UIA_SeparatorControlTypeId ||
        ct == UIA_ScrollBarControlTypeId ||
        ct == UIA_ThumbControlTypeId) {
        return false;
    }
    return true;
}

bool IntersectRectSimple(const RECT& a, const RECT& b, RECT& out) {
    out.left   = std::max(a.left, b.left);
    out.top    = std::max(a.top, b.top);
    out.right  = std::min(a.right, b.right);
    out.bottom = std::min(a.bottom, b.bottom);
    return (out.right > out.left) && (out.bottom > out.top);
}

bool PointInRect(POINT pt, const RECT& r) {
    return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
}

bool NearSameRect(const RECT& a, const RECT& b) {
    return std::abs(a.left - b.left) <= 4 &&
           std::abs(a.top - b.top) <= 4 &&
           std::abs(a.right - b.right) <= 4 &&
           std::abs(a.bottom - b.bottom) <= 4;
}

void AddUniqueRect(std::vector<RECT>& list, const RECT& r) {
    for (const auto& existing : list) {
        if (NearSameRect(existing, r)) return;
    }
    list.push_back(r);
}

inline uint64_t PackGridCell(int gx, int gy) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(gx)) << 32) |
           static_cast<uint64_t>(static_cast<uint32_t>(gy));
}

bool ReadCachedBounds(IUIAutomationElement* el, RECT& outRect, CONTROLTYPEID& outType) {
    outType = UIA_CustomControlTypeId;
    if (!el) return false;

    BOOL off = FALSE;
    if (SUCCEEDED(el->get_CachedIsOffscreen(&off)) && off) {
        return false;
    }

    RECT rc{};
    if (FAILED(el->get_CachedBoundingRectangle(&rc))) return false;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return false;

    el->get_CachedControlType(&outType);
    outRect = rc;
    return true;
}

} // namespace

struct UiaScanner::SharedState {
    volatile LONG refCount = 1;
    volatile LONG stopFlag = 0;

    int originX = 0;
    int originY = 0;

    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;

    HWND notifyHwnd = nullptr;
    UINT notifyMsg = 0;

    // Pending coalesced request (latest wins)
    int reqWindowId = -1;
    HWND reqTargetHwnd = nullptr;
    RECT reqWinScreenRect{};
    POINT reqScreenPt{};
    UINT reqDpi = 96;
    bool reqValid = false;

    // Finished results waiting for UI thread
    std::vector<UiaScanResult> results;

    // O(1) per-HWND 28dp grid cell deduplication + negative cache (P8)
    std::unordered_set<HWND> emptyUiaWindows;
    std::unordered_map<HWND, std::unordered_set<uint64_t>> scannedCells;
};

void UiaScanner::ReleaseState(SharedState* st) {
    if (st && InterlockedDecrement(&st->refCount) == 0) {
        delete st;
    }
}

UiaScanner::~UiaScanner() {
    Stop();
}

void UiaScanner::Start(HWND notifyHwnd, UINT notifyMsg, int originX, int originY) {
    Stop();

    auto* st = new SharedState{};
    st->refCount = 2; // 1 for UiaScanner + 1 for worker thread
    st->originX = originX;
    st->originY = originY;
    st->notifyHwnd = notifyHwnd;
    st->notifyMsg = notifyMsg;

    HANDLE hTh = CreateThread(nullptr, 0, WorkerThreadProc, st, 0, nullptr);
    if (!hTh) {
        st->refCount = 1;
        ReleaseState(st);
        return;
    }

    state_ = st;
    hThread_ = hTh;
}

void UiaScanner::Stop() {
    if (!state_) return;

    InterlockedExchange(&state_->stopFlag, 1);
    {
        SrwLockGuard lk(&state_->lock);
        state_->notifyHwnd = nullptr;
        state_->reqValid = false;
    }
    WakeAllConditionVariable(&state_->cv);

    if (hThread_) {
        // Wait briefly for quick normal exit; if worker is stuck in a hung third-party app's UIA IPC,
        // safely detach so Esc / Confirm NEVER freezes the overlay UI (B5).
        WaitForSingleObject(hThread_, 50);
        CloseHandle(hThread_);
        hThread_ = nullptr;
    }

    ReleaseState(state_);
    state_ = nullptr;
}

void UiaScanner::RequestScanAt(int windowId, HWND targetHwnd, const RECT& winScreenRect, POINT screenPt, UINT dpi) {
    if (!state_ || !targetHwnd || InterlockedCompareExchange(&state_->stopFlag, 0, 0) != 0) return;

    int cellSz = std::max(16, ScalePx(28, dpi));
    int gx = (screenPt.x >= 0) ? (screenPt.x / cellSz) : ((screenPt.x - cellSz + 1) / cellSz);
    int gy = (screenPt.y >= 0) ? (screenPt.y / cellSz) : ((screenPt.y - cellSz + 1) / cellSz);
    uint64_t cellKey = PackGridCell(gx, gy);

    {
        SrwLockGuard lk(&state_->lock);
        if (state_->emptyUiaWindows.count(targetHwnd) > 0) return;
        auto it = state_->scannedCells.find(targetHwnd);
        if (it != state_->scannedCells.end() && it->second.count(cellKey) > 0) {
            return;
        }

        state_->reqWindowId = windowId;
        state_->reqTargetHwnd = targetHwnd;
        state_->reqWinScreenRect = winScreenRect;
        state_->reqScreenPt = screenPt;
        state_->reqDpi = dpi;
        state_->reqValid = true;
    }
    WakeConditionVariable(&state_->cv);
}

std::vector<UiaScanResult> UiaScanner::TakeResults() {
    std::vector<UiaScanResult> out;
    if (!state_) return out;
    SrwLockGuard lk(&state_->lock);
    out.swap(state_->results);
    return out;
}

DWORD WINAPI UiaScanner::WorkerThreadProc(LPVOID param) {
    auto* st = static_cast<SharedState*>(param);
    auto isStopped = [&]() { return InterlockedCompareExchange(&st->stopFlag, 0, 0) != 0; };

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hrCom)) {
        {
            ComPtr<IUIAutomation> uia;
            if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) && uia) {
                // B5: Bound cross-process UIA connection & transaction timeouts to ~200ms
                ComPtr<IUIAutomation2> uia2;
                if (SUCCEEDED(uia.As(&uia2)) && uia2) {
                    uia2->put_ConnectionTimeout(200);
                    uia2->put_TransactionTimeout(200);
                }

                ComPtr<IUIAutomationCacheRequest> cacheReq;
                if (SUCCEEDED(uia->CreateCacheRequest(&cacheReq)) && cacheReq) {
                    cacheReq->AddProperty(UIA_BoundingRectanglePropertyId);
                    cacheReq->AddProperty(UIA_IsOffscreenPropertyId);
                    cacheReq->AddProperty(UIA_ControlTypePropertyId);
                    cacheReq->put_TreeScope(static_cast<TreeScope>(TreeScope_Element | TreeScope_Children));

                    ComPtr<IUIAutomationCondition> ctrlCond;
                    if (SUCCEEDED(uia->get_ControlViewCondition(&ctrlCond)) && ctrlCond) {
                        cacheReq->put_TreeFilter(ctrlCond.Get());
                    }

                    std::unordered_map<HWND, ComPtr<IUIAutomationElement>> rootCache;

                    while (!isStopped()) {
                        int reqWinId = -1;
                        HWND reqHwnd = nullptr;
                        RECT reqWinRect{};
                        POINT reqPt{};
                        UINT reqDpi = 96;

                        {
                            SrwLockGuard lk(&st->lock);
                            while (!isStopped() && !st->reqValid) {
                                SleepConditionVariableSRW(&st->cv, &st->lock, INFINITE, 0);
                            }
                            if (isStopped()) break;
                            reqWinId   = st->reqWindowId;
                            reqHwnd    = st->reqTargetHwnd;
                            reqWinRect = st->reqWinScreenRect;
                            reqPt      = st->reqScreenPt;
                            reqDpi     = st->reqDpi;
                            st->reqValid = false;
                        }

                        // Coalesce rapid sweeps (~18ms)
                        Sleep(18);
                        if (isStopped()) break;
                        {
                            SrwLockGuard lk(&st->lock);
                            if (st->reqValid) {
                                reqWinId   = st->reqWindowId;
                                reqHwnd    = st->reqTargetHwnd;
                                reqWinRect = st->reqWinScreenRect;
                                reqPt      = st->reqScreenPt;
                                reqDpi     = st->reqDpi;
                                st->reqValid = false;
                            }
                        }

                        int cellSz = std::max(16, ScalePx(28, reqDpi));
                        int gx = (reqPt.x >= 0) ? (reqPt.x / cellSz) : ((reqPt.x - cellSz + 1) / cellSz);
                        int gy = (reqPt.y >= 0) ? (reqPt.y / cellSz) : ((reqPt.y - cellSz + 1) / cellSz);
                        uint64_t cellKey = PackGridCell(gx, gy);

                        {
                            SrwLockGuard lk(&st->lock);
                            if (st->emptyUiaWindows.count(reqHwnd) > 0) continue;
                            st->scannedCells[reqHwnd].insert(cellKey);
                        }

                        ComPtr<IUIAutomationElement> rootEl;
                        bool rootHasCachedKids = false;
                        auto rootIt = rootCache.find(reqHwnd);
                        if (rootIt != rootCache.end()) {
                            rootEl = rootIt->second;
                            rootHasCachedKids = false;
                        } else {
                            if (SUCCEEDED(uia->ElementFromHandleBuildCache(reqHwnd, cacheReq.Get(), &rootEl)) && rootEl) {
                                rootCache[reqHwnd] = rootEl;
                                rootHasCachedKids = true;
                            }
                        }
                        if (!rootEl || isStopped()) continue;

                        const DWORD startTick = GetTickCount();
                        constexpr DWORD kTimeBudgetMs = 140;
                        constexpr int kMaxDepth = 16;
                        constexpr int kMaxExpansions = 36;

                        const long long winArea =
                            static_cast<long long>(std::max<LONG>(1, reqWinRect.right - reqWinRect.left)) *
                            static_cast<long long>(std::max<LONG>(1, reqWinRect.bottom - reqWinRect.top));
                        const int minW = std::max(28, ScalePx(26, reqDpi));
                        const int minH = std::max(22, ScalePx(20, reqDpi));

                        std::vector<RECT> foundLocal;
                        foundLocal.reserve(32);

                        struct Node {
                            ComPtr<IUIAutomationElement> el;
                            int depth;
                            bool hasCachedChildren;
                        };
                        std::vector<Node> stack;
                        stack.push_back({ rootEl, 0, rootHasCachedKids });

                        int expansions = 0;
                        int rootDirectChildrenCount = 0;
                        bool inspectedRoot = false;

                        while (!stack.empty() && !isStopped() && expansions < kMaxExpansions) {
                            if (GetTickCount() - startTick > kTimeBudgetMs) break;

                            Node cur = std::move(stack.back());
                            stack.pop_back();
                            ++expansions;

                            ComPtr<IUIAutomationElement> cachedEl = cur.el;
                            if (!cur.hasCachedChildren) {
                                ComPtr<IUIAutomationElement> updated;
                                if (FAILED(cur.el->BuildUpdatedCache(cacheReq.Get(), &updated)) || !updated) {
                                    continue;
                                }
                                cachedEl = updated;
                            }

                            ComPtr<IUIAutomationElementArray> kids;
                            if (FAILED(cachedEl->GetCachedChildren(&kids)) || !kids) continue;

                            int len = 0;
                            kids->get_Length(&len);
                            if (cur.depth == 0) {
                                inspectedRoot = true;
                                rootDirectChildrenCount = len;
                            }
                            if (len <= 0) continue;

                            int scanLimit = std::min(len, 160);
                            std::vector<std::pair<ComPtr<IUIAutomationElement>, long long>> matchingBranches;

                            for (int i = 0; i < scanLimit && !isStopped(); ++i) {
                                ComPtr<IUIAutomationElement> ch;
                                if (FAILED(kids->GetElement(i, &ch)) || !ch) continue;

                                RECT rc{};
                                CONTROLTYPEID ct = UIA_CustomControlTypeId;
                                if (!ReadCachedBounds(ch.Get(), rc, ct)) continue;

                                RECT clipped{};
                                if (!IntersectRectSimple(rc, reqWinRect, clipped)) continue;

                                int cw = clipped.right - clipped.left;
                                int chH = clipped.bottom - clipped.top;
                                if (cw < minW || chH < minH) continue;

                                long long area = static_cast<long long>(cw) * static_cast<long long>(chH);
                                bool meaningful = IsMeaningfulUiaControl(ct);

                                bool isMajorSibling = (len <= 14 && area * 100 >= winArea * 4 && area * 100 < winArea * 95);
                                bool containsPt = PointInRect(reqPt, clipped);

                                if (meaningful && area * 100 < winArea * 95 && (containsPt || isMajorSibling)) {
                                    RECT local{
                                        clipped.left - st->originX,
                                        clipped.top - st->originY,
                                        clipped.right - st->originX,
                                        clipped.bottom - st->originY
                                    };
                                    AddUniqueRect(foundLocal, local);
                                }

                                if (containsPt && cur.depth + 1 < kMaxDepth) {
                                    matchingBranches.emplace_back(std::move(ch), area);
                                }
                            }

                            if (matchingBranches.size() > 1) {
                                std::sort(matchingBranches.begin(), matchingBranches.end(),
                                          [](const auto& a, const auto& b) { return a.second > b.second; });
                            }
                            for (auto& mb : matchingBranches) {
                                stack.push_back({ std::move(mb.first), cur.depth + 1, false });
                            }
                        }

                        if (inspectedRoot && foundLocal.empty() && expansions <= 4 && rootDirectChildrenCount <= 3 &&
                            (GetTickCount() - startTick) < 60) {
                            SrwLockGuard lk(&st->lock);
                            if (st->scannedCells[reqHwnd].size() >= 2) {
                                st->emptyUiaWindows.insert(reqHwnd);
                            }
                        }

                        if (!foundLocal.empty() && !isStopped()) {
                            HWND targetNotify = nullptr;
                            UINT msg = 0;
                            {
                                SrwLockGuard lk(&st->lock);
                                if (!isStopped() && st->notifyHwnd) {
                                    st->results.push_back(UiaScanResult{ reqWinId, std::move(foundLocal) });
                                    targetNotify = st->notifyHwnd;
                                    msg = st->notifyMsg;
                                }
                            }
                            if (targetNotify) {
                                PostMessageW(targetNotify, msg, 0, 0);
                            }
                        }
                    }

                    rootCache.clear();
                }
            }
        }
        CoUninitialize();
    }

    ReleaseState(st);
    return 0;
}

} // namespace dc
