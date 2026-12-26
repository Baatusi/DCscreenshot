#include "image_io.h"
#include "../common/path_util.h"
#include <algorithm>
#include <cstring>
#include <cstdio>

namespace dc {

namespace {

bool GetEncoderClsid(const wchar_t* mimeType, CLSID& outClsid) {
    UINT num = 0;
    UINT size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;

    std::vector<uint8_t> buf(size);
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok) return false;

    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(codecs[i].MimeType, mimeType) == 0) {
            outClsid = codecs[i].Clsid;
            return true;
        }
    }
    return false;
}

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
    return candidate;
}

bool CopyGdiplusBitmapToClipboard(Gdiplus::Bitmap& bmp, HWND ownerHwnd) {
    const int w = static_cast<int>(bmp.GetWidth());
    const int h = static_cast<int>(bmp.GetHeight());
    if (w <= 0 || h <= 0) return false;

    Gdiplus::Rect lockRect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&lockRect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return false;
    }

    // 24-bit bottom-up DIB is universally supported by WeChat, QQ, Office, browsers, Paint, etc.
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
    bih.biHeight = h; // positive = bottom-up
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(imgBytes);
    std::memcpy(ptr, &bih, sizeof(bih));

    uint8_t* dstBase = ptr + sizeof(BITMAPINFOHEADER);
    const uint8_t* srcBase = static_cast<const uint8_t*>(bd.Scan0);

    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = srcBase + static_cast<ptrdiff_t>(y) * bd.Stride;
        uint8_t* dstRow = dstBase + static_cast<size_t>(h - 1 - y) * dstStride;
        for (int x = 0; x < w; ++x) {
            dstRow[x * 3 + 0] = srcRow[x * 4 + 0]; // B
            dstRow[x * 3 + 1] = srcRow[x * 4 + 1]; // G
            dstRow[x * 3 + 2] = srcRow[x * 4 + 2]; // R
        }
        // Zero pad bytes if any
        for (size_t p = static_cast<size_t>(w) * 3; p < dstStride; ++p) {
            dstRow[p] = 0;
        }
    }

    GlobalUnlock(hMem);
    bmp.UnlockBits(&bd);

    // Retry briefly in case another clipboard utility holds the clipboard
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

} // namespace

std::unique_ptr<Gdiplus::Bitmap> BuildFinalBitmap(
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

    auto bmp = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppARGB);
    if (bmp->GetLastStatus() != Gdiplus::Ok) return nullptr;

    Gdiplus::Rect lockRect(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp->LockBits(&lockRect, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return nullptr;
    }

    const size_t srcStride = static_cast<size_t>(screen.width) * 4;
    uint8_t* dstBase = static_cast<uint8_t*>(bd.Scan0);
    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = screen.pixels + static_cast<size_t>(top + y) * srcStride + static_cast<size_t>(left) * 4;
        uint8_t* dstRow = dstBase + static_cast<ptrdiff_t>(y) * bd.Stride;
        std::memcpy(dstRow, srcRow, static_cast<size_t>(w) * 4);
    }
    bmp->UnlockBits(&bd);

    // Composite anti-aliased brush strokes directly onto native-resolution image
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

ExportResult ExportScreenshot(
    const CapturedScreen& screen,
    const RECT& localSel,
    const std::vector<BrushStroke>& strokes,
    const AppConfig& cfg,
    HWND ownerHwnd) {

    ExportResult res{};
    auto bmp = BuildFinalBitmap(screen, localSel, strokes);
    if (!bmp) return res;

    if (cfg.copyToClipboard) {
        res.copiedClipboard = CopyGdiplusBitmapToClipboard(*bmp, ownerHwnd);
    }

    if (cfg.saveToFile) {
        std::wstring targetDir = ResolvePathFromExe(cfg.saveDir);
        if (!IsDirectoryWritable(targetDir)) {
            targetDir = GetFallbackPicturesDir();
            res.usedFallbackDir = true;
        }

        std::wstring filePath = BuildUniqueFilename(targetDir, cfg.imageFormat);
        CLSID clsid{};
        bool hasEncoder = false;
        Gdiplus::Status st = Gdiplus::GenericError;

        if (cfg.imageFormat == ImageFormat::JPG) {
            hasEncoder = GetEncoderClsid(L"image/jpeg", clsid);
            if (hasEncoder) {
                ULONG quality = static_cast<ULONG>(std::clamp(cfg.jpgQuality, 50, 100));
                Gdiplus::EncoderParameters params{};
                params.Count = 1;
                params.Parameter[0].Guid = Gdiplus::EncoderQuality;
                params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
                params.Parameter[0].NumberOfValues = 1;
                params.Parameter[0].Value = &quality;
                st = bmp->Save(filePath.c_str(), &clsid, &params);
            }
        } else {
            hasEncoder = GetEncoderClsid(L"image/png", clsid);
            if (hasEncoder) {
                st = bmp->Save(filePath.c_str(), &clsid, nullptr);
            }
        }

        if (st == Gdiplus::Ok) {
            res.savedFile = true;
            res.savedPath = filePath;
        }
    }

    return res;
}

} // namespace dc
