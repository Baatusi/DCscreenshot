#include "capture.h"
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace dc {

namespace {

using CreateD3D11DevFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
                                          const D3D_FEATURE_LEVEL*, UINT, UINT,
                                          ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using CreateDxgiFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);

// Keep d3d11.dll / dxgi.dll loaded once HDR is first used so COM Release() can never jump
// into an unloaded DLL (fixes B1), while still incurring zero load cost when HDR is off.
CreateD3D11DevFn GetD3D11CreateDeviceFn() {
    static CreateD3D11DevFn fn = []() -> CreateD3D11DevFn {
        HMODULE h = LoadLibraryW(L"d3d11.dll");
        return h ? reinterpret_cast<CreateD3D11DevFn>(GetProcAddress(h, "D3D11CreateDevice")) : nullptr;
    }();
    return fn;
}

CreateDxgiFactory1Fn GetCreateDxgiFactory1Fn() {
    static CreateDxgiFactory1Fn fn = []() -> CreateDxgiFactory1Fn {
        HMODULE h = LoadLibraryW(L"dxgi.dll");
        return h ? reinterpret_cast<CreateDxgiFactory1Fn>(GetProcAddress(h, "CreateDXGIFactory1")) : nullptr;
    }();
    return fn;
}

bool CreateTopDownDib(int w, int h, HBITMAP& outBmp, uint8_t*& outBits) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hBmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hdc) ReleaseDC(nullptr, hdc);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        return false;
    }
    outBmp = hBmp;
    outBits = static_cast<uint8_t*>(bits);
    return true;
}

inline float HalfToFloatSlow(uint16_t h) {
    uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
    uint32_t exp  = (static_cast<uint32_t>(h) >> 10) & 0x1Fu;
    uint32_t mant = static_cast<uint32_t>(h) & 0x03FFu;
    uint32_t bits = 0;

    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 1;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x03FFu;
            bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }

    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline uint8_t LinearToSrgbSlow(float v) {
    if (v <= 0.0f || !std::isfinite(v)) return 0;
    if (v >= 1.0f) return 255;
    float s = (v <= 0.0031308f) ? (12.92f * v) : (1.055f * std::powf(v, 1.0f / 2.4f) - 0.055f);
    int iv = static_cast<int>(s * 255.0f + 0.5f);
    return static_cast<uint8_t>(std::clamp(iv, 0, 255));
}

// Precomputed LUTs built once on first HDR capture (P4: eliminates millions of per-pixel powf calls)
struct HdrLuts {
    static constexpr int kSrgbTableSize = 4096;
    std::vector<float> halfToFloat;
    std::vector<uint8_t> linearToSrgb;

    HdrLuts() {
        halfToFloat.resize(65536);
        for (uint32_t i = 0; i < 65536; ++i) {
            float v = HalfToFloatSlow(static_cast<uint16_t>(i));
            halfToFloat[i] = (std::isfinite(v) && v > 0.0f) ? v : 0.0f;
        }
        linearToSrgb.resize(kSrgbTableSize);
        for (int i = 0; i < kSrgbTableSize; ++i) {
            float v = static_cast<float>(i) / static_cast<float>(kSrgbTableSize - 1);
            linearToSrgb[static_cast<size_t>(i)] = LinearToSrgbSlow(v);
        }
    }

    inline uint8_t MapLinearToSrgb(float v) const {
        if (v <= 0.0f) return 0;
        if (v >= 1.0f) return 255;
        int idx = static_cast<int>(v * static_cast<float>(kSrgbTableSize - 1) + 0.5f);
        return linearToSrgb[static_cast<size_t>(std::clamp(idx, 0, kSrgbTableSize - 1))];
    }
};

const HdrLuts& GetHdrLuts() {
    static const HdrLuts luts;
    return luts;
}

float QuerySdrWhiteScaleForDevice(const wchar_t* gdiDeviceName) {
    UINT32 pathCount = 0;
    UINT32 modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0) {
        return 1.0f;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) {
        return 1.0f;
    }

    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
        srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        srcName.header.size = sizeof(srcName);
        srcName.header.adapterId = paths[i].sourceInfo.adapterId;
        srcName.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) continue;

        if (_wcsicmp(srcName.viewGdiDeviceName, gdiDeviceName) == 0) {
            DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel{};
            whiteLevel.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
            whiteLevel.header.size = sizeof(whiteLevel);
            whiteLevel.header.adapterId = paths[i].targetInfo.adapterId;
            whiteLevel.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&whiteLevel.header) == ERROR_SUCCESS && whiteLevel.SDRWhiteLevel > 0) {
                return static_cast<float>(whiteLevel.SDRWhiteLevel) / 1000.0f;
            }
            break;
        }
    }
    return 1.0f;
}

#pragma optimize("t", on)
void ConvertHdrSurfaceToBgrx(
    const uint8_t* srcData,
    UINT srcRowPitch,
    int monW,
    int monH,
    int dstOffsetX,
    int dstOffsetY,
    float invScale,
    CapturedScreen& screen) {

    const HdrLuts& luts = GetHdrLuts();
    const float* h2f = luts.halfToFloat.data();

    // Sample stride to check whether genuine HDR highlights (> 1.08x SDR white) exist in frame
    float maxObserved = 1.0f;
    for (int y = 0; y < monH; y += 8) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(srcData + static_cast<size_t>(y) * srcRowPitch);
        for (int x = 0; x < monW; x += 8) {
            float r = h2f[row[x * 4 + 0]] * invScale;
            float g = h2f[row[x * 4 + 1]] * invScale;
            float b = h2f[row[x * 4 + 2]] * invScale;
            float m = std::max({ r, g, b });
            if (m > maxObserved) maxObserved = m;
        }
    }
    const bool hasHdrPeaks = (maxObserved > 1.08f);

    const int xStart = std::max(0, -dstOffsetX);
    const int xEnd   = std::min(monW, screen.width - dstOffsetX);
    if (xStart >= xEnd) return;

    if (!hasHdrPeaks) {
        // Fast path: pure SDR desktop on HDR monitor -> 65536-byte single-table lookup (3 lookups/pixel!)
        std::vector<uint8_t> halfToSrgb(65536);
        for (uint32_t i = 0; i < 65536; ++i) {
            halfToSrgb[i] = luts.MapLinearToSrgb(h2f[i] * invScale);
        }
        const uint8_t* lut = halfToSrgb.data();

        for (int y = 0; y < monH; ++y) {
            int dy = dstOffsetY + y;
            if (dy < 0 || dy >= screen.height) continue;
            const uint16_t* srcRow = reinterpret_cast<const uint16_t*>(srcData + static_cast<size_t>(y) * srcRowPitch);
            uint8_t* dstRow = screen.pixels + static_cast<size_t>(dy) * screen.width * 4;

            for (int x = xStart; x < xEnd; ++x) {
                uint8_t* dst = dstRow + static_cast<size_t>(dstOffsetX + x) * 4;
                dst[0] = lut[srcRow[x * 4 + 2]];
                dst[1] = lut[srcRow[x * 4 + 1]];
                dst[2] = lut[srcRow[x * 4 + 0]];
                dst[3] = 255;
            }
        }
    } else {
        // Highlight-preserving HDR path: halfToFloat LUT + smooth roll-off + linearToSrgb LUT
        for (int y = 0; y < monH; ++y) {
            int dy = dstOffsetY + y;
            if (dy < 0 || dy >= screen.height) continue;
            const uint16_t* srcRow = reinterpret_cast<const uint16_t*>(srcData + static_cast<size_t>(y) * srcRowPitch);
            uint8_t* dstRow = screen.pixels + static_cast<size_t>(dy) * screen.width * 4;

            for (int x = xStart; x < xEnd; ++x) {
                float r = h2f[srcRow[x * 4 + 0]] * invScale;
                float g = h2f[srcRow[x * 4 + 1]] * invScale;
                float b = h2f[srcRow[x * 4 + 2]] * invScale;

                float maxC = std::max({ r, g, b });
                if (maxC > 0.92f) {
                    float compressed = 0.92f + 0.08f * std::tanhf((maxC - 0.92f) / 0.16f);
                    float ratio = compressed / maxC;
                    r *= ratio;
                    g *= ratio;
                    b *= ratio;
                }

                uint8_t* dst = dstRow + static_cast<size_t>(dstOffsetX + x) * 4;
                dst[0] = luts.MapLinearToSrgb(b);
                dst[1] = luts.MapLinearToSrgb(g);
                dst[2] = luts.MapLinearToSrgb(r);
                dst[3] = 255;
            }
        }
    }
}
#pragma optimize("", on)

bool TryCaptureHdrOutput(IDXGIAdapter1* adapter, IDXGIOutput* output, const DXGI_OUTPUT_DESC1& desc1, CapturedScreen& screen) {
    auto pCreateDevice = GetD3D11CreateDeviceFn();
    if (!pCreateDevice) return false;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    HRESULT hr = pCreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, &fl, &ctx);
    if (FAILED(hr) || !device || !ctx) return false;

    ComPtr<IDXGIOutput5> output5;
    hr = output->QueryInterface(IID_PPV_ARGS(&output5));
    if (FAILED(hr) || !output5) return false;

    DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT };
    ComPtr<IDXGIOutputDuplication> dupl;
    hr = output5->DuplicateOutput1(device.Get(), 0, 1, formats, &dupl);
    if (FAILED(hr) || !dupl) return false;

    // Fast static-desktop friendly frame acquisition (B10): at most 2 short attempts (~75ms max)
    ComPtr<IDXGIResource> desktopRes;
    bool gotFrame = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        ComPtr<IDXGIResource> res;
        hr = dupl->AcquireNextFrame(attempt == 0 ? 40 : 35, &frameInfo, &res);
        if (SUCCEEDED(hr) && res) {
            if (frameInfo.LastPresentTime.QuadPart != 0 || attempt == 1) {
                desktopRes = res;
                gotFrame = true;
                break;
            }
            // First frame had LastPresentTime == 0; release and allow one brief retry
            dupl->ReleaseFrame();
        } else {
            break;
        }
    }

    if (!gotFrame || !desktopRes) return false;

    ComPtr<ID3D11Texture2D> gpuTex;
    hr = desktopRes.As(&gpuTex);
    if (FAILED(hr) || !gpuTex) {
        dupl->ReleaseFrame();
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    gpuTex->GetDesc(&td);

    int monW = desc1.DesktopCoordinates.right - desc1.DesktopCoordinates.left;
    int monH = desc1.DesktopCoordinates.bottom - desc1.DesktopCoordinates.top;
    if (td.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
        static_cast<int>(td.Width) != monW || static_cast<int>(td.Height) != monH) {
        dupl->ReleaseFrame();
        return false;
    }

    D3D11_TEXTURE2D_DESC stageDesc = td;
    stageDesc.Usage = D3D11_USAGE_STAGING;
    stageDesc.BindFlags = 0;
    stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stageDesc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> staging;
    hr = device->CreateTexture2D(&stageDesc, nullptr, &staging);
    if (FAILED(hr) || !staging) {
        dupl->ReleaseFrame();
        return false;
    }

    ctx->CopyResource(staging.Get(), gpuTex.Get());
    dupl->ReleaseFrame();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return false;

    float sdrScale = QuerySdrWhiteScaleForDevice(desc1.DeviceName);
    if (sdrScale < 0.5f) sdrScale = 1.0f;

    ConvertHdrSurfaceToBgrx(
        static_cast<const uint8_t*>(mapped.pData),
        mapped.RowPitch,
        monW, monH,
        desc1.DesktopCoordinates.left - screen.originX,
        desc1.DesktopCoordinates.top - screen.originY,
        1.0f / sdrScale,
        screen);

    ctx->Unmap(staging.Get(), 0);
    return true;
}

void PatchHdrOutputs(CapturedScreen& screen) {
    auto pCreateFactory = GetCreateDxgiFactory1Fn();
    if (!pCreateFactory) return;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(pCreateFactory(IID_PPV_ARGS(&factory))) || !factory) return;

    for (UINT ai = 0; ; ++ai) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) continue;

        for (UINT oi = 0; ; ++oi) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;
            if (!output) continue;

            ComPtr<IDXGIOutput6> output6;
            if (FAILED(output.As(&output6)) || !output6) continue;

            DXGI_OUTPUT_DESC1 desc1{};
            if (FAILED(output6->GetDesc1(&desc1))) continue;

            if (desc1.AttachedToDesktop && desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                TryCaptureHdrOutput(adapter.Get(), output.Get(), desc1, screen);
            }
        }
    }
}

} // namespace

bool CaptureVirtualScreen(bool enableHdrToneMapping, CapturedScreen& out) {
    out.Release();

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return false;

    HBITMAP hBmp = nullptr;
    uint8_t* bits = nullptr;
    if (!CreateTopDownDib(vw, vh, hBmp, bits)) return false;

    HDC screenDC = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(screenDC);
    if (!screenDC || !memDC) {
        if (memDC) DeleteDC(memDC);
        if (screenDC) ReleaseDC(nullptr, screenDC);
        DeleteObject(hBmp);
        return false;
    }

    HGDIOBJ oldObj = SelectObject(memDC, hBmp);
    BOOL ok = BitBlt(memDC, 0, 0, vw, vh, screenDC, vx, vy, SRCCOPY | CAPTUREBLT);
    SelectObject(memDC, oldObj);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);

    if (!ok) {
        DeleteObject(hBmp);
        return false;
    }

    out.originX = vx;
    out.originY = vy;
    out.width = vw;
    out.height = vh;
    out.hBitmap = hBmp;
    out.pixels = bits;

    // Optional DXGI HDR scRGB tone-mapping patch on active HDR monitors
    if (enableHdrToneMapping) {
        PatchHdrOutputs(out);
    }

    return true;
}

} // namespace dc
