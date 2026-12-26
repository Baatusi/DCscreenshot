#include "uia_scanner.h"
#include "../common/dpi.h"
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace dc {

namespace {

bool IsMeaningfulUiaControl(CONTROLTYPEID ct) {
    // Skip inline text runs so hovering paragraphs frames the card/group/bubble cleanly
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

bool ReadCachedBounds(IUIAutomationElement* el, RECT& outRect, bool& outOffscreen, CONTROLTYPEID& outType) {
    outOffscreen = false;
    outType = UIA_CustomControlTypeId;
    if (!el) return false;

    BOOL off = FALSE;
    if (SUCCEEDED(el->get_CachedIsOffscreen(&off)) && off) {
        outOffscreen = true;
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

UiaScanner::~UiaScanner() {
    Stop();
}

void UiaScanner::Start(HWND notifyHwnd, UINT notifyMsg, int originX, int originY) {
    Stop();
    notifyHwnd_ = notifyHwnd;
    notifyMsg_ = notifyMsg;
    originX_ = originX;
    originY_ = originY;
    stopFlag_.store(false);

    {
        std::lock_guard<std::mutex> lk(reqMutex_);
        pending_ = PendingRequest{};
    }
    {
        std::lock_guard<std::mutex> lk(resMutex_);
        results_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(cacheMutex_);
        emptyUiaWindows_.clear();
        scannedSpots_.clear();
    }

    worker_ = std::thread(&UiaScanner::WorkerLoop, this);
}

void UiaScanner::Stop() {
    stopFlag_.store(true);
    reqCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    notifyHwnd_ = nullptr;
}

void UiaScanner::RequestScanAt(int windowId, HWND targetHwnd, const RECT& winScreenRect, POINT screenPt, UINT dpi) {
    if (stopFlag_.load() || !targetHwnd || !worker_.joinable()) return;

    {
        std::lock_guard<std::mutex> lk(cacheMutex_);
        if (emptyUiaWindows_.count(targetHwnd) > 0) return;

        auto it = scannedSpots_.find(targetHwnd);
        if (it != scannedSpots_.end()) {
            int radius = ScalePx(28, dpi);
            for (const auto& p : it->second) {
                if (std::abs(p.x - screenPt.x) <= radius && std::abs(p.y - screenPt.y) <= radius) {
                    return; // Already scanned right around this spot!
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(reqMutex_);
        pending_.windowId = windowId;
        pending_.targetHwnd = targetHwnd;
        pending_.winScreenRect = winScreenRect;
        pending_.screenPt = screenPt;
        pending_.dpi = dpi;
        pending_.valid = true;
    }
    reqCv_.notify_one();
}

std::vector<UiaScanResult> UiaScanner::TakeResults() {
    std::lock_guard<std::mutex> lk(resMutex_);
    std::vector<UiaScanResult> out;
    out.swap(results_);
    return out;
}

void UiaScanner::WorkerLoop() {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hrCom)) return;

    ComPtr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) || !uia) {
        CoUninitialize();
        return;
    }

    ComPtr<IUIAutomationCacheRequest> cacheReq;
    if (FAILED(uia->CreateCacheRequest(&cacheReq)) || !cacheReq) {
        uia.Reset();
        CoUninitialize();
        return;
    }

    cacheReq->AddProperty(UIA_BoundingRectanglePropertyId);
    cacheReq->AddProperty(UIA_IsOffscreenPropertyId);
    cacheReq->AddProperty(UIA_ControlTypePropertyId);
    cacheReq->put_TreeScope(static_cast<TreeScope>(TreeScope_Element | TreeScope_Children));

    ComPtr<IUIAutomationCondition> ctrlCond;
    if (SUCCEEDED(uia->get_ControlViewCondition(&ctrlCond)) && ctrlCond) {
        cacheReq->put_TreeFilter(ctrlCond.Get());
    }

    // Per-session cached root element per HWND (avoids redundant ElementFromHandle RPCs)
    std::unordered_map<HWND, ComPtr<IUIAutomationElement>> rootCache;

    while (!stopFlag_.load()) {
        PendingRequest req{};
        {
            std::unique_lock<std::mutex> lk(reqMutex_);
            reqCv_.wait(lk, [&]() { return stopFlag_.load() || pending_.valid; });
            if (stopFlag_.load()) break;
            req = pending_;
            pending_.valid = false;
        }

        // Brief coalesce pause (~18ms) so rapid mouse sweeps skip intermediate spots effortlessly
        Sleep(18);
        if (stopFlag_.load()) break;
        {
            std::lock_guard<std::mutex> lk(reqMutex_);
            if (pending_.valid) {
                req = pending_;
                pending_.valid = false;
            }
        }

        // Record spot as scanned before running so we don't spin on the same area
        {
            std::lock_guard<std::mutex> lk(cacheMutex_);
            if (emptyUiaWindows_.count(req.targetHwnd) > 0) continue;
            scannedSpots_[req.targetHwnd].push_back(req.screenPt);
        }

        ComPtr<IUIAutomationElement> rootEl;
        bool rootHasCachedKids = false;
        auto rootIt = rootCache.find(req.targetHwnd);
        if (rootIt != rootCache.end()) {
            rootEl = rootIt->second;
            rootHasCachedKids = false; // Refresh direct children in case Chromium lazily activated UIA
        } else {
            if (SUCCEEDED(uia->ElementFromHandleBuildCache(req.targetHwnd, cacheReq.Get(), &rootEl)) && rootEl) {
                rootCache[req.targetHwnd] = rootEl;
                rootHasCachedKids = true;
            }
        }
        if (!rootEl || stopFlag_.load()) continue;

        const DWORD startTick = GetTickCount();
        constexpr DWORD kTimeBudgetMs = 140;
        constexpr int kMaxDepth = 16;
        constexpr int kMaxExpansions = 36;

        const long long winArea =
            static_cast<long long>(std::max<LONG>(1, req.winScreenRect.right - req.winScreenRect.left)) *
            static_cast<long long>(std::max<LONG>(1, req.winScreenRect.bottom - req.winScreenRect.top));
        const int minW = std::max(28, ScalePx(26, req.dpi));
        const int minH = std::max(22, ScalePx(20, req.dpi));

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

        while (!stack.empty() && !stopFlag_.load() && expansions < kMaxExpansions) {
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

            // Cap pathological flat lists so we never stall on huge DOM tables
            int scanLimit = std::min(len, 160);
            std::vector<std::pair<ComPtr<IUIAutomationElement>, long long>> matchingBranches;

            for (int i = 0; i < scanLimit && !stopFlag_.load(); ++i) {
                ComPtr<IUIAutomationElement> ch;
                if (FAILED(kids->GetElement(i, &ch)) || !ch) continue;

                RECT rc{};
                bool offscreen = false;
                CONTROLTYPEID ct = UIA_CustomControlTypeId;
                if (!ReadCachedBounds(ch.Get(), rc, offscreen, ct)) continue;

                RECT clipped{};
                if (!IntersectRectSimple(rc, req.winScreenRect, clipped)) continue;

                int cw = clipped.right - clipped.left;
                int chH = clipped.bottom - clipped.top;
                if (cw < minW || chH < minH) continue;

                long long area = static_cast<long long>(cw) * static_cast<long long>(chH);
                bool meaningful = IsMeaningfulUiaControl(ct);

                // Cache major layout siblings (e.g. Sidebar / ChatArea / EditorPane) proactively!
                bool isMajorSibling = (len <= 14 && area * 100 >= winArea * 4 && area * 100 < winArea * 95);
                bool containsPt = PointInRect(req.screenPt, clipped);

                if (meaningful && area * 100 < winArea * 95 && (containsPt || isMajorSibling)) {
                    RECT local{
                        clipped.left - originX_,
                        clipped.top - originY_,
                        clipped.right - originX_,
                        clipped.bottom - originY_
                    };
                    AddUniqueRect(foundLocal, local);
                }

                if (containsPt && cur.depth + 1 < kMaxDepth) {
                    matchingBranches.emplace_back(std::move(ch), area);
                }
            }

            // Push matching branches onto DFS stack (larger first so smaller / deeper runs first,
            // while still allowing backtracking out of empty siblings like Intermediate D3D Window!)
            if (matchingBranches.size() > 1) {
                std::sort(matchingBranches.begin(), matchingBranches.end(),
                          [](const auto& a, const auto& b) { return a.second > b.second; });
            }
            for (auto& mb : matchingBranches) {
                stack.push_back({ std::move(mb.first), cur.depth + 1, false });
            }
        }

        // Negative-cache windows that expose zero meaningful UIA children (e.g. GPU Skia canvas like WeChat 4.x)
        // Only mark negative if we completed quickly without hitting timeout (not a lazy Chromium wake-up!)
        if (inspectedRoot && foundLocal.empty() && expansions <= 4 && rootDirectChildrenCount <= 3 &&
            (GetTickCount() - startTick) < 60) {
            std::lock_guard<std::mutex> lk(cacheMutex_);
            // Wait until at least 2 probes on this HWND return empty (gives Chromium/Electron 1 chance to wake up)
            if (scannedSpots_[req.targetHwnd].size() >= 2) {
                emptyUiaWindows_.insert(req.targetHwnd);
            }
        }

        if (!foundLocal.empty() && !stopFlag_.load() && notifyHwnd_) {
            {
                std::lock_guard<std::mutex> lk(resMutex_);
                results_.push_back(UiaScanResult{ req.windowId, std::move(foundLocal) });
            }
            PostMessageW(notifyHwnd_, notifyMsg_, 0, 0);
        }
    }

    rootCache.clear();
    ctrlCond.Reset();
    cacheReq.Reset();
    uia.Reset();
    CoUninitialize();
}

} // namespace dc
