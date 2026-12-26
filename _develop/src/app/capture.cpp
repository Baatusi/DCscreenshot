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

// IEEE 754 binary16 (float16) to float32 conversion
inline float HalfToFloat(uint16_t h) {
    uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
    uint32_t exp  = (static_cast<uint32_t>(h) >> 10) & 0x1Fu;
    uint32_t mant = static_cast<uint32_t>(h) & 0x03FFu;
    uint32_t bits = 0;

    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            // Subnormal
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

inline uint8_t LinearToSrgbByte(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    float s = (v <= 0.0031308f) ? (12.92f * v) : (1.055f * std::powf(v, 1.0f / 2.4f) - 0.055f);
    int iv = static_cast<int>(s * 255.0f + 0.5f);
    return static_cast<uint8_t>(std::clamp(iv, 0, 255));
}

// Query Windows Display SDR Content Brightness (white level relative to 80 nits)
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
                // Per Windows DisplayConfig docs: SDRWhiteLevel is in units of 1/1000 of 80 nits
                return static_cast<float>(whiteLevel.SDRWhiteLevel) / 1000.0f;
            }
            break;
        }
    }
    return 1.0f;
}

bool TryCaptureHdrOutput(IDXGIAdapter1* adapter, IDXGIOutput* output, const DXGI_OUTPUT_DESC1& desc1, CapturedScreen& screen) {
    using CreateDevFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
                                         const D3D_FEATURE_LEVEL*, UINT, UINT,
                                         ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    HMODULE hD3D11 = LoadLibraryW(L"d3d11.dll");
    if (!hD3D11) return false;
    auto pCreateDevice = reinterpret_cast<CreateDevFn>(GetProcAddress(hD3D11, "D3D11CreateDevice"));
    if (!pCreateDevice) {
        FreeLibrary(hD3D11);
        return false;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    HRESULT hr = pCreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, &fl, &ctx);
    if (FAILED(hr) || !device || !ctx) {
        FreeLibrary(hD3D11);
        return false;
    }

    ComPtr<IDXGIOutput5> output5;
    hr = output->QueryInterface(IID_PPV_ARGS(&output5));
    if (FAILED(hr) || !output5) {
        FreeLibrary(hD3D11);
        return false;
    }

    DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT };
    ComPtr<IDXGIOutputDuplication> dupl;
    hr = output5->DuplicateOutput1(device.Get(), 0, 1, formats, &dupl);
    if (FAILED(hr) || !dupl) {
        FreeLibrary(hD3D11);
        return false;
    }

    // Acquire a valid desktop frame (first call right after DuplicateOutput1 may return empty frame)
    ComPtr<IDXGIResource> desktopRes;
    bool gotFrame = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        ComPtr<IDXGIResource> res;
        hr = dupl->AcquireNextFrame(120, &frameInfo, &res);
        if (SUCCEEDED(hr) && res) {
            if (frameInfo.LastPresentTime.QuadPart != 0 || attempt >= 2) {
                desktopRes = res;
                gotFrame = true;
                break;
            }
            dupl->ReleaseFrame();
            Sleep(15);
        } else if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            Sleep(15);
        } else {
            break;
        }
    }

    if (!gotFrame || !desktopRes) {
        FreeLibrary(hD3D11);
        return false;
    }

    ComPtr<ID3D11Texture2D> gpuTex;
    hr = desktopRes.As(&gpuTex);
    if (FAILED(hr) || !gpuTex) {
        dupl->ReleaseFrame();
        FreeLibrary(hD3D11);
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    gpuTex->GetDesc(&td);

    int monW = desc1.DesktopCoordinates.right - desc1.DesktopCoordinates.left;
    int monH = desc1.DesktopCoordinates.bottom - desc1.DesktopCoordinates.top;
    if (td.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
        static_cast<int>(td.Width) != monW || static_cast<int>(td.Height) != monH) {
        dupl->ReleaseFrame();
        FreeLibrary(hD3D11);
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
        FreeLibrary(hD3D11);
        return false;
    }

    ctx->CopyResource(staging.Get(), gpuTex.Get());
    dupl->ReleaseFrame();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        FreeLibrary(hD3D11);
        return false;
    }

    float sdrScale = QuerySdrWhiteScaleForDevice(desc1.DeviceName);
    if (sdrScale < 0.5f) sdrScale = 1.0f;
    float invScale = 1.0f / sdrScale;

    // Sample stride to check whether genuine HDR highlights (> 1.05x SDR white) exist in frame
    float maxObserved = 1.0f;
    for (int y = 0; y < monH; y += 8) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
        for (int x = 0; x < monW; x += 8) {
            float r = HalfToFloat(row[x * 4 + 0]) * invScale;
            float g = HalfToFloat(row[x * 4 + 1]) * invScale;
            float b = HalfToFloat(row[x * 4 + 2]) * invScale;
            float m = std::max({r, g, b});
            if (std::isfinite(m) && m > maxObserved) maxObserved = m;
        }
    }
    const bool hasHdrPeaks = (maxObserved > 1.08f);

    int dstOffsetX = desc1.DesktopCoordinates.left - screen.originX;
    int dstOffsetY = desc1.DesktopCoordinates.top - screen.originY;

    for (int y = 0; y < monH; ++y) {
        int dy = dstOffsetY + y;
        if (dy < 0 || dy >= screen.height) continue;
        const uint16_t* srcRow = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
        uint8_t* dstRow = screen.pixels + static_cast<size_t>(dy) * screen.width * 4;

        for (int x = 0; x < monW; ++x) {
            int dx = dstOffsetX + x;
            if (dx < 0 || dx >= screen.width) continue;

            float r = HalfToFloat(srcRow[x * 4 + 0]) * invScale;
            float g = HalfToFloat(srcRow[x * 4 + 1]) * invScale;
            float b = HalfToFloat(srcRow[x * 4 + 2]) * invScale;

            r = (r > 0.0f && std::isfinite(r)) ? r : 0.0f;
            g = (g > 0.0f && std::isfinite(g)) ? g : 0.0f;
            b = (b > 0.0f && std::isfinite(b)) ? b : 0.0f;

            // Smooth white-preserving highlight compression only when actual HDR peaks exist
            if (hasHdrPeaks) {
                float maxC = std::max({r, g, b});
                if (maxC > 0.92f) {
                    float compressed = 0.92f + 0.08f * std::tanhf((maxC - 0.92f) / 0.16f);
                    float ratio = compressed / maxC;
                    r *= ratio;
                    g *= ratio;
                    b *= ratio;
                }
            }

            uint8_t* dst = dstRow + dx * 4;
            dst[0] = LinearToSrgbByte(b);
            dst[1] = LinearToSrgbByte(g);
            dst[2] = LinearToSrgbByte(r);
            dst[3] = 255;
        }
    }

    ctx->Unmap(staging.Get(), 0);
    FreeLibrary(hD3D11);
    return true;
}

bool PatchHdrOutputs(CapturedScreen& screen) {
    HMODULE hDxgi = LoadLibraryW(L"dxgi.dll");
    if (!hDxgi) return false;

    using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    auto pCreateFactory = reinterpret_cast<CreateFactoryFn>(GetProcAddress(hDxgi, "CreateDXGIFactory1"));
    if (!pCreateFactory) {
        FreeLibrary(hDxgi);
        return false;
    }

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(pCreateFactory(IID_PPV_ARGS(&factory))) || !factory) {
        FreeLibrary(hDxgi);
        return false;
    }

    bool anyHdrPatched = false;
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
                if (TryCaptureHdrOutput(adapter.Get(), output.Get(), desc1, screen)) {
                    anyHdrPatched = true;
                }
            }
        }
    }

    FreeLibrary(hDxgi);
    return anyHdrPatched;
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

    // Force opaque alpha channel across all captured pixels
    const size_t totalPixels = static_cast<size_t>(vw) * static_cast<size_t>(vh);
    uint32_t* px32 = reinterpret_cast<uint32_t*>(bits);
    for (size_t i = 0; i < totalPixels; ++i) {
        px32[i] |= 0xFF000000u;
    }

    out.originX = vx;
    out.originY = vy;
    out.width = vw;
    out.height = vh;
    out.hBitmap = hBmp;
    out.pixels = bits;

    // Optional DXGI HDR scRGB tone-mapping patch on active HDR monitors
    if (enableHdrToneMapping) {
        out.hdrApplied = PatchHdrOutputs(out);
    }

    // Pre-build darkened backdrop bitmap for zero-latency overlay painting
    HBITMAP hDim = nullptr;
    uint8_t* dimBits = nullptr;
    if (CreateTopDownDib(vw, vh, hDim, dimBits)) {
        const size_t totalBytes = totalPixels * 4;
        for (size_t i = 0; i < totalBytes; i += 4) {
            // ~50% dim factor (132 / 256)
            dimBits[i + 0] = static_cast<uint8_t>((static_cast<unsigned>(bits[i + 0]) * 132u) >> 8);
            dimBits[i + 1] = static_cast<uint8_t>((static_cast<unsigned>(bits[i + 1]) * 132u) >> 8);
            dimBits[i + 2] = static_cast<uint8_t>((static_cast<unsigned>(bits[i + 2]) * 132u) >> 8);
            dimBits[i + 3] = 255;
        }
        out.hDimBitmap = hDim;
        out.dimPixels = dimBits;
    }

    return true;
}

} // namespace dc
