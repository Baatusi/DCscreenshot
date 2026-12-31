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
    uint8_t* pixels = nullptr; // 32-bit top-down BGRX (stride = width * 4)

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

            other.hBitmap = nullptr;
            other.pixels = nullptr;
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
        width = 0;
        height = 0;
    }

    bool Valid() const { return hBitmap != nullptr && pixels != nullptr && width > 0 && height > 0; }
};

bool CaptureVirtualScreen(bool enableHdrToneMapping, CapturedScreen& out);

} // namespace dc
