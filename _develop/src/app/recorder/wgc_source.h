#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <string>

namespace dc {

struct WgcCaptureConfig {
    // If targetHwnd != nullptr, captures that exact window (CreateForWindow);
    // otherwise captures targetMonitor (CreateForMonitor) and crops to cropRectInMonitor.
    HWND targetHwnd = nullptr;
    HMONITOR targetMonitor = nullptr;
    RECT cropRectInMonitor{};
    bool captureCursor = true;
};

struct WgcFrameInfo {
    ID3D11Texture2D* texture = nullptr; // Borrowed pointer valid until next AcquireLatestFrame / Stop
    int texWidth = 0;                   // Valid content width in texture
    int texHeight = 0;                  // Valid content height in texture
    RECT sourceCrop{};                  // Valid visual sub-rect inside texture (clamped)
    bool windowClosed = false;
    bool hasNewFrame = false;
};

// Pure WinRT ABI Windows.Graphics.Capture source with on-demand dynamic loading.
// Zero C++/WinRT projection bloat, zero static d3d11/combase dependencies at app startup.
class WgcSource {
public:
    WgcSource();
    ~WgcSource();

    WgcSource(const WgcSource&) = delete;
    WgcSource& operator=(const WgcSource&) = delete;

    bool Start(const WgcCaptureConfig& cfg, std::wstring& outError);
    void Stop();

    // Thread-safe check for target window closure (safe to poll while paused)
    bool IsTargetClosed() const;

    // Drains WGC frame pool keeping the newest GPU frame in an owned texture so pool buffers
    // are immediately returned. On static desktops, returns the previously held GPU texture cleanly.
    bool AcquireLatestFrame(WgcFrameInfo& out);

    ID3D11Device* Device() const { return device_.Get(); }
    ID3D11DeviceContext* Context() const { return context_.Get(); }
    int InitialOutputWidth() const { return initOutW_; }
    int InitialOutputHeight() const { return initOutH_; }

private:
    struct Impl;
    Impl* impl_ = nullptr;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> latestTex_;
    int latestTexCapW_ = 0;
    int latestTexCapH_ = 0;
    int latestValidW_ = 0;
    int latestValidH_ = 0;
    int initOutW_ = 0;
    int initOutH_ = 0;
    WgcCaptureConfig cfg_{};
    bool hasFrameYet_ = false;
};

} // namespace dc
