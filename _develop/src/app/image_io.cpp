#include "image_io.h"
#include "../common/path_util.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace dc {

namespace {

// Standard built-in Windows GDI+ encoder CLSIDs (P8: avoids enumerating codecs every save)
constexpr CLSID kClsidPng  = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
constexpr CLSID kClsidJpeg = { 0x557CF401, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };

volatile LONG g_pendingSaveCount = 0;

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring BuildUniqueFilename(const std::wstring& dir, ImageFormat fmt) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    const wchar_t* ext = (fmt == ImageFormat::JPG) ? L".jpg" : L".png";
    wchar_t base[64]{};
    swprintf_s(base, L"Screenshot_%04d%02d%02d_%02d%02d%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::wstring candidate = JoinPath(dir, std::wstring(base) + ext);
    if (!FileExists(candidate)) return candidate;

    for (int i = 1; i <= 999; ++i) {
        wchar_t suffix[16]{};
        swprintf_s(suffix, L"_%02d", i);
        candidate = JoinPath(dir, std::wstring(base) + suffix + ext);
        if (!FileExists(candidate)) return candidate;
    }

    // Fallback with monotonic tick + counter so we never overwrite an existing file
    static volatile LONG s_fallbackSeq = 0;
    ULONGLONG tick = GetTickCount64();
    for (int attempt = 0; attempt < 64; ++attempt) {
        LONG seq = InterlockedIncrement(&s_fallbackSeq);
        wchar_t suffix[48]{};
        swprintf_s(suffix, L"_%llu_%ld", tick, seq);
        candidate = JoinPath(dir, std::wstring(base) + suffix + ext);
        if (!FileExists(candidate)) return candidate;
    }
    return candidate;
}

bool CopyBgrxPixelsToClipboard(const uint8_t* srcBase, ptrdiff_t srcStride, int w, int h, HWND ownerHwnd) {
    if (!srcBase || w <= 0 || h <= 0) return false;

    // 24-bit bottom-up DIB is universally compatible across WeChat, QQ, Office, browsers, Paint, etc.
    const size_t dstStride = ((static_cast<size_t>(w) * 3 + 3) & ~static_cast<size_t>(3));
    const size_t imgBytes = dstStride * static_cast<size_t>(h);
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + imgBytes;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (!hMem) return false;

    uint8_t* ptr = static_cast<uint8_t*>(GlobalLock(hMem));
    if (!ptr) {
        GlobalFree(hMem);
        return false;
    }

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h; // positive = bottom-up
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(imgBytes);
    std::memcpy(ptr, &bih, sizeof(bih));

    uint8_t* dstBase = ptr + sizeof(BITMAPINFOHEADER);
    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = srcBase + static_cast<ptrdiff_t>(y) * srcStride;
        uint8_t* dstRow = dstBase + static_cast<size_t>(h - 1 - y) * dstStride;
        for (int x = 0; x < w; ++x) {
            dstRow[x * 3 + 0] = srcRow[x * 4 + 0]; // B
            dstRow[x * 3 + 1] = srcRow[x * 4 + 1]; // G
            dstRow[x * 3 + 2] = srcRow[x * 4 + 2]; // R
        }
        for (size_t p = static_cast<size_t>(w) * 3; p < dstStride; ++p) {
            dstRow[p] = 0;
        }
    }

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

    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, hMem)) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    CloseClipboard();
    return true;
}

bool CopyGdiplusBitmapToClipboard(Gdiplus::Bitmap& bmp, HWND ownerHwnd) {
    const int w = static_cast<int>(bmp.GetWidth());
    const int h = static_cast<int>(bmp.GetHeight());
    if (w <= 0 || h <= 0) return false;

    Gdiplus::Rect lockRect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&lockRect, Gdiplus::ImageLockModeRead, PixelFormat24bppRGB, &bd) != Gdiplus::Ok) {
        return false;
    }

    const size_t dstStride = ((static_cast<size_t>(w) * 3 + 3) & ~static_cast<size_t>(3));
    const size_t imgBytes = dstStride * static_cast<size_t>(h);
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + imgBytes;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (!hMem) {
        bmp.UnlockBits(&bd);
        return false;
    }
    uint8_t* ptr = static_cast<uint8_t*>(GlobalLock(hMem));
    if (!ptr) {
        GlobalFree(hMem);
        bmp.UnlockBits(&bd);
        return false;
    }

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h; // bottom-up 24-bit DIB
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(imgBytes);
    std::memcpy(ptr, &bih, sizeof(bih));

    const uint8_t* srcBase = static_cast<const uint8_t*>(bd.Scan0);
    uint8_t* dstBase = ptr + sizeof(BITMAPINFOHEADER);
    const size_t rowBytes = static_cast<size_t>(w) * 3;
    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = srcBase + static_cast<ptrdiff_t>(y) * bd.Stride;
        uint8_t* dstRow = dstBase + static_cast<size_t>(h - 1 - y) * dstStride;
        std::memcpy(dstRow, srcRow, rowBytes);
        for (size_t p = rowBytes; p < dstStride; ++p) dstRow[p] = 0;
    }

    GlobalUnlock(hMem);
    bmp.UnlockBits(&bd);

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

    EmptyClipboard();
    if (!SetClipboardData(CF_DIB, hMem)) {
        CloseClipboard();
        GlobalFree(hMem);
        return false;
    }
    CloseClipboard();
    return true;
}

// Build a standalone cropped 24bppRGB bitmap so GDI+ writes true 24-bit PNG (color type 2, no alpha!)
std::unique_ptr<Gdiplus::Bitmap> BuildCroppedBitmap(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes) {

    int left   = std::clamp<int>(localSel.left, 0, screen.width);
    int top    = std::clamp<int>(localSel.top, 0, screen.height);
    int right  = std::clamp<int>(localSel.right, 0, screen.width);
    int bottom = std::clamp<int>(localSel.bottom, 0, screen.height);
    int w = right - left;
    int h = bottom - top;
    if (w <= 0 || h <= 0 || !screen.Valid()) return nullptr;

    auto bmp = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat24bppRGB);
    if (bmp->GetLastStatus() != Gdiplus::Ok) return nullptr;

    Gdiplus::Rect lockRect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp->LockBits(&lockRect, Gdiplus::ImageLockModeWrite, PixelFormat24bppRGB, &bd) != Gdiplus::Ok) {
        return nullptr;
    }

    const size_t srcStride = static_cast<size_t>(screen.width) * 4;
    uint8_t* dstBase = static_cast<uint8_t*>(bd.Scan0);
    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = screen.pixels + static_cast<size_t>(top + y) * srcStride + static_cast<size_t>(left) * 4;
        uint8_t* dstRow = dstBase + static_cast<ptrdiff_t>(y) * bd.Stride;
        for (int x = 0; x < w; ++x) {
            dstRow[x * 3 + 0] = srcRow[x * 4 + 0]; // B
            dstRow[x * 3 + 1] = srcRow[x * 4 + 1]; // G
            dstRow[x * 3 + 2] = srcRow[x * 4 + 2]; // R
        }
    }
    bmp->UnlockBits(&bd);

    if (!strokes.empty()) {
        Gdiplus::Graphics g(bmp.get());
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.TranslateTransform(static_cast<Gdiplus::REAL>(-left), static_cast<Gdiplus::REAL>(-top));

        for (const auto& s : strokes) {
            if (s.points.empty()) continue;
            Gdiplus::Color col(255, GetRValue(s.color), GetGValue(s.color), GetBValue(s.color));
            if (s.points.size() == 1) {
                Gdiplus::SolidBrush br(col);
                Gdiplus::REAL r = s.width * 0.5f;
                g.FillEllipse(&br, s.points[0].x - r, s.points[0].y - r, s.width, s.width);
            } else {
                Gdiplus::Pen pen(col, s.width);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                pen.SetLineJoin(Gdiplus::LineJoinRound);

                std::vector<Gdiplus::PointF> pts;
                pts.reserve(s.points.size());
                for (const auto& p : s.points) {
                    pts.emplace_back(static_cast<Gdiplus::REAL>(p.x), static_cast<Gdiplus::REAL>(p.y));
                }
                g.DrawLines(&pen, pts.data(), static_cast<INT>(pts.size()));
            }
        }
    }

    return bmp;
}

bool TrySaveBitmapToDir(Gdiplus::Bitmap& bmp, const std::wstring& dir, ImageFormat fmt, int jpgQuality, std::wstring& outPath) {
    if (!EnsureDirectoryExists(dir)) return false;
    std::wstring filePath = BuildUniqueFilename(dir, fmt);

    Gdiplus::Status st = Gdiplus::GenericError;
    if (fmt == ImageFormat::JPG) {
        ULONG quality = static_cast<ULONG>(std::clamp(jpgQuality, 50, 100));
        Gdiplus::EncoderParameters params{};
        params.Count = 1;
        params.Parameter[0].Guid = Gdiplus::EncoderQuality;
        params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
        params.Parameter[0].NumberOfValues = 1;
        params.Parameter[0].Value = &quality;
        st = bmp.Save(filePath.c_str(), &kClsidJpeg, &params);
    } else {
        st = bmp.Save(filePath.c_str(), &kClsidPng, nullptr);
    }

    if (st == Gdiplus::Ok) {
        outPath = std::move(filePath);
        return true;
    }
    return false;
}

struct AsyncSaveJob {
    std::unique_ptr<Gdiplus::Bitmap> bitmap;
    std::wstring saveDir;
    ImageFormat format = ImageFormat::PNG;
    int jpgQuality = 95;
    bool copiedClipboard = false;
    HWND notifyHwnd = nullptr;
    UINT notifyMsg = 0;
};

DWORD WINAPI AsyncSaveThreadProc(LPVOID param) {
    std::unique_ptr<AsyncSaveJob> job(static_cast<AsyncSaveJob*>(param));
    auto* res = new ExportResult{};
    res->copiedClipboard = job->copiedClipboard;

    // P8: attempt direct save without probe temp file; fall back only if save fails
    std::wstring targetDir = ResolvePathFromExe(job->saveDir);
    if (TrySaveBitmapToDir(*job->bitmap, targetDir, job->format, job->jpgQuality, res->savedPath)) {
        res->savedFile = true;
    } else {
        std::wstring fallbackDir = GetFallbackPicturesDir();
        if (TrySaveBitmapToDir(*job->bitmap, fallbackDir, job->format, job->jpgQuality, res->savedPath)) {
            res->savedFile = true;
            res->usedFallbackDir = true;
        }
    }

    // Release bitmap before notifying UI thread
    job->bitmap.reset();

    if (job->notifyHwnd && IsWindow(job->notifyHwnd)) {
        if (!PostMessageW(job->notifyHwnd, job->notifyMsg, 0, reinterpret_cast<LPARAM>(res))) {
            delete res;
        }
    } else {
        delete res;
    }

    InterlockedDecrement(&g_pendingSaveCount);
    return 0;
}

} // namespace

bool ExportScreenshotAsync(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes,
    const AppConfig& cfg,
    HWND ownerHwnd,
    HWND notifyHwnd,
    UINT notifyMsg,
    ExportResult& outImmediate) {

    outImmediate = ExportResult{};

    int left   = std::clamp<int>(localSel.left, 0, screen.width);
    int top    = std::clamp<int>(localSel.top, 0, screen.height);
    int right  = std::clamp<int>(localSel.right, 0, screen.width);
    int bottom = std::clamp<int>(localSel.bottom, 0, screen.height);
    int w = right - left;
    int h = bottom - top;
    if (w <= 0 || h <= 0 || !screen.Valid()) return false;

    // Fast zero-copy path when only copying to clipboard with no brush strokes (P8)
    if (!cfg.saveToFile && strokes.empty()) {
        if (cfg.copyToClipboard) {
            const ptrdiff_t stride = static_cast<ptrdiff_t>(screen.width) * 4;
            const uint8_t* startPtr = screen.pixels + static_cast<size_t>(top) * static_cast<size_t>(stride) + static_cast<size_t>(left) * 4;
            outImmediate.copiedClipboard = CopyBgrxPixelsToClipboard(startPtr, stride, w, h, ownerHwnd);
        }
        return false;
    }

    auto bmp = BuildCroppedBitmap(screen, localSel, strokes);
    if (!bmp) return false;

    // Always copy clipboard synchronously on UI thread (~2ms) so user can Ctrl+V immediately
    if (cfg.copyToClipboard) {
        outImmediate.copiedClipboard = CopyGdiplusBitmapToClipboard(*bmp, ownerHwnd);
    }

    if (!cfg.saveToFile) {
        return false;
    }

    // Offload PNG/JPG encoding + disk write to background Win32 thread (B9)
    auto* job = new AsyncSaveJob{};
    job->bitmap = std::move(bmp);
    job->saveDir = cfg.saveDir;
    job->format = cfg.imageFormat;
    job->jpgQuality = cfg.jpgQuality;
    job->copiedClipboard = outImmediate.copiedClipboard;
    job->notifyHwnd = notifyHwnd;
    job->notifyMsg = notifyMsg;

    InterlockedIncrement(&g_pendingSaveCount);
    HANDLE hThread = CreateThread(nullptr, 0, AsyncSaveThreadProc, job, 0, nullptr);
    if (!hThread) {
        // Fallback: save synchronously if thread creation fails
        std::wstring targetDir = ResolvePathFromExe(job->saveDir);
        if (TrySaveBitmapToDir(*job->bitmap, targetDir, job->format, job->jpgQuality, outImmediate.savedPath)) {
            outImmediate.savedFile = true;
        } else {
            std::wstring fallbackDir = GetFallbackPicturesDir();
            if (TrySaveBitmapToDir(*job->bitmap, fallbackDir, job->format, job->jpgQuality, outImmediate.savedPath)) {
                outImmediate.savedFile = true;
                outImmediate.usedFallbackDir = true;
            }
        }
        delete job;
        InterlockedDecrement(&g_pendingSaveCount);
        return false;
    }

    CloseHandle(hThread);
    return true;
}

void WaitForPendingSaves(DWORD timeoutMs) {
    DWORD start = GetTickCount();
    while (InterlockedCompareExchange(&g_pendingSaveCount, 0, 0) > 0) {
        if (GetTickCount() - start >= timeoutMs) break;
        Sleep(15);
    }
}

} // namespace dc
