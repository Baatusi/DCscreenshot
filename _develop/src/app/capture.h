#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <utility>

namespace dc {

struct CapturedScreen {
    int originX = 0;
    int originY = 0;
    int width = 0;
    int height = 0;

    HBITMAP hBitmap = nullptr;
    uint8_t* pixels = nullptr;    // 32-bit top-down BGRA (stride = width * 4)

    HBITMAP hDimBitmap = nullptr;
    uint8_t* dimPixels = nullptr; // Pre-darkened copy for flicker-free overlay rendering

    bool hdrApplied = false;

    CapturedScreen() = default;
    ~CapturedScreen() { Release(); }

    CapturedScreen(const CapturedScreen&) = delete;
    CapturedScreen& operator=(const CapturedScreen&) = delete;

    CapturedScreen(CapturedScreen&& other) noexcept {
        *this = std::move(other);
    }

    CapturedScreen& operator=(CapturedScreen&& other) noexcept {
        if (this != &other) {
            Release();
            originX = other.originX;
            originY = other.originY;
            width = other.width;
            height = other.height;
            hBitmap = other.hBitmap;
            pixels = other.pixels;
            hDimBitmap = other.hDimBitmap;
            dimPixels = other.dimPixels;
            hdrApplied = other.hdrApplied;

            other.hBitmap = nullptr;
            other.pixels = nullptr;
            other.hDimBitmap = nullptr;
            other.dimPixels = nullptr;
            other.width = 0;
            other.height = 0;
        }
        return *this;
    }

    void Release() {
        if (hBitmap) {
            DeleteObject(hBitmap);
            hBitmap = nullptr;
            pixels = nullptr;
        }
        if (hDimBitmap) {
            DeleteObject(hDimBitmap);
            hDimBitmap = nullptr;
            dimPixels = nullptr;
        }
        width = 0;
        height = 0;
        hdrApplied = false;
    }

    bool Valid() const { return hBitmap != nullptr && pixels != nullptr && width > 0 && height > 0; }
};

bool CaptureVirtualScreen(bool enableHdrToneMapping, CapturedScreen& out);

} // namespace dc
