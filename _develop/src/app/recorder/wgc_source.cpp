#include "wgc_source.h"
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <d3d11_4.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <algorithm>
#include <cstdlib>

using Microsoft::WRL::ComPtr;
namespace WGC = ABI::Windows::Graphics::Capture;
namespace WGDX = ABI::Windows::Graphics::DirectX;
namespace WGD3D = ABI::Windows::Graphics::DirectX::Direct3D11;

namespace dc {

namespace {

using CreateD3D11DevFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
                                          const D3D_FEATURE_LEVEL*, UINT, UINT,
                                          ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using CreateWinRtD3DFn = HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**);
using RoGetActFactoryFn = HRESULT(WINAPI*)(HSTRING, REFIID, void**);
using WinCreateStrRefFn = HRESULT(WINAPI*)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);

struct WgcApis {
    CreateD3D11DevFn d3d11CreateDevice = nullptr;
    CreateWinRtD3DFn createDirect3D11DeviceFromDXGIDevice = nullptr;
    RoGetActFactoryFn roGetActivationFactory = nullptr;
    WinCreateStrRefFn windowsCreateStringReference = nullptr;
    bool loaded = false;
};

// Pin dynamically loaded system DLLs once first used so COM Release() never hits unloaded DLLs
const WgcApis& GetWgcApis() {
    static const WgcApis apis = []() {
        WgcApis a{};
        HMODULE hD3D11 = LoadLibraryW(L"d3d11.dll");
        HMODULE hCombase = LoadLibraryW(L"combase.dll");
        if (hD3D11) {
            a.d3d11CreateDevice = reinterpret_cast<CreateD3D11DevFn>(GetProcAddress(hD3D11, "D3D11CreateDevice"));
            a.createDirect3D11DeviceFromDXGIDevice = reinterpret_cast<CreateWinRtD3DFn>(
                GetProcAddress(hD3D11, "CreateDirect3D11DeviceFromDXGIDevice"));
        }
        if (hCombase) {
            a.roGetActivationFactory = reinterpret_cast<RoGetActFactoryFn>(GetProcAddress(hCombase, "RoGetActivationFactory"));
            a.windowsCreateStringReference = reinterpret_cast<WinCreateStrRefFn>(
                GetProcAddress(hCombase, "WindowsCreateStringReference"));
        }
        a.loaded = (a.d3d11CreateDevice && a.createDirect3D11DeviceFromDXGIDevice &&
                    a.roGetActivationFactory && a.windowsCreateStringReference);
        return a;
    }();
    return apis;
}

template <typename T>
HRESULT GetWinRtActivationFactory(const WgcApis& apis, const wchar_t* className, ComPtr<T>& outFactory) {
    HSTRING_HEADER hdr{};
    HSTRING hstr = nullptr;
    UINT32 len = static_cast<UINT32>(wcslen(className));
    HRESULT hr = apis.windowsCreateStringReference(className, len, &hdr, &hstr);
    if (FAILED(hr)) return hr;
    return apis.roGetActivationFactory(hstr, IID_PPV_ARGS(&outFactory));
}

// Self-contained COM ref-counted handler for IGraphicsCaptureItem::Closed (BUG-05: zero dangling raw pointer on Stop)
class ItemClosedHandler final : public ABI::Windows::Foundation::ITypedEventHandler<WGC::GraphicsCaptureItem*, IInspectable*> {
public:
    ItemClosedHandler() = default;

    bool IsClosed() const { return InterlockedCompareExchange(&closed_, 0, 0) != 0; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IAgileObject) ||
            riid == __uuidof(ABI::Windows::Foundation::ITypedEventHandler<WGC::GraphicsCaptureItem*, IInspectable*>)) {
            *ppv = static_cast<ABI::Windows::Foundation::ITypedEventHandler<WGC::GraphicsCaptureItem*, IInspectable*>*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&ref_));
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(WGC::IGraphicsCaptureItem*, IInspectable*) override {
        InterlockedExchange(&closed_, 1);
        return S_OK;
    }

private:
    volatile LONG ref_ = 1;
    mutable volatile LONG closed_ = 0;
};

// BUG-01: WGC CreateForWindow on Win10/11 already captures DWMWA_EXTENDED_FRAME_BOUNDS (no shadow margins).
// Only strip non-client shadow margins if WGC actually delivered the larger GetWindowRect surface,
// and never re-crop using minimized (-32000,-32000) coordinates while IsIconic(hwnd).
RECT ComputeWindowVisualCrop(HWND hwnd, int texW, int texH) {
    RECT full{ 0, 0, texW, texH };
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return full;

    RECT winRc{};
    RECT extRc{};
    if (!GetWindowRect(hwnd, &winRc)) return full;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extRc, sizeof(extRc)))) {
        return full;
    }

    const int winW = winRc.right - winRc.left;
    const int winH = winRc.bottom - winRc.top;
    const int extW = extRc.right - extRc.left;
    const int extH = extRc.bottom - extRc.top;

    if (std::abs(texW - extW) <= 2 && std::abs(texH - extH) <= 2) {
        return full;
    }

    if (std::abs(texW - winW) <= 2 && std::abs(texH - winH) <= 2 && (extW < winW || extH < winH)) {
        int insetL = std::max<int>(0, extRc.left - winRc.left);
        int insetT = std::max<int>(0, extRc.top - winRc.top);
        int insetR = std::max<int>(0, winRc.right - extRc.right);
        int insetB = std::max<int>(0, winRc.bottom - extRc.bottom);

        RECT cropped{
            std::clamp(insetL, 0, std::max(0, texW - 2)),
            std::clamp(insetT, 0, std::max(0, texH - 2)),
            std::clamp(texW - insetR, 2, texW),
            std::clamp(texH - insetB, 2, texH)
        };
        if (cropped.right - cropped.left >= 16 && cropped.bottom - cropped.top >= 16) {
            return cropped;
        }
    }
    return full;
}

RECT ClampMonitorCrop(const RECT& req, int monW, int monH) {
    int l = std::clamp<int>(req.left, 0, std::max(0, monW - 2));
    int t = std::clamp<int>(req.top, 0, std::max(0, monH - 2));
    int r = std::clamp<int>(req.right, l + 2, monW);
    int b = std::clamp<int>(req.bottom, t + 2, monH);
    if (r <= l || b <= t) {
        return RECT{ 0, 0, std::max(2, monW), std::max(2, monH) };
    }
    return RECT{ l, t, r, b };
}

} // namespace

struct WgcSource::Impl {
    ComPtr<WGD3D::IDirect3DDevice> winrtDevice;
    ComPtr<WGC::IGraphicsCaptureItem> captureItem;
    ComPtr<WGC::IDirect3D11CaptureFramePool> framePool;
    ComPtr<WGC::IGraphicsCaptureSession> session;
    ComPtr<ItemClosedHandler> closedHandler;
    EventRegistrationToken closedToken{};
    bool hasClosedToken = false;
    ABI::Windows::Graphics::SizeInt32 poolSize{};
};

WgcSource::WgcSource() = default;

WgcSource::~WgcSource() {
    Stop();
}

bool WgcSource::IsTargetClosed() const {
    if (impl_ && impl_->closedHandler && impl_->closedHandler->IsClosed()) {
        return true;
    }
    if (cfg_.targetHwnd && !IsWindow(cfg_.targetHwnd)) {
        return true;
    }
    return false;
}

bool WgcSource::Start(const WgcCaptureConfig& cfg, std::wstring& outError) {
    Stop();
    outError.clear();
    cfg_ = cfg;

    const auto& apis = GetWgcApis();
    if (!apis.loaded) {
        outError = L"当前系统不支持 Windows.Graphics.Capture（需要 Windows 10 1903 及以上版本）。";
        return false;
    }

    // Create D3D11 device with BGRA + VIDEO support (enables GPU VideoProcessor BGRA->NV12)
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL obtained{};

    HRESULT hr = apis.d3d11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        &device_, &obtained, &context_);
    if (FAILED(hr) || !device_ || !context_) {
        hr = apis.d3d11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &device_, &obtained, &context_);
    }
    if (FAILED(hr) || !device_ || !context_) {
        outError = L"初始化 Direct3D 11 录屏设备失败。";
        Stop();
        return false;
    }

    // Enable thread-safe D3D11 device access across WGC, VideoProcessor, and Media Foundation HW MFT
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }

    ComPtr<IDXGIDevice> dxgiDev;
    hr = device_.As(&dxgiDev);
    if (FAILED(hr) || !dxgiDev) {
        outError = L"获取 DXGI 设备接口失败。";
        Stop();
        return false;
    }

    ComPtr<IInspectable> inspectableDev;
    hr = apis.createDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), &inspectableDev);
    if (FAILED(hr) || !inspectableDev) {
        outError = L"创建 WinRT Direct3D 设备失败。";
        Stop();
        return false;
    }

    auto* impl = new Impl{};
    impl_ = impl;

    hr = inspectableDev.As(&impl->winrtDevice);
    if (FAILED(hr) || !impl->winrtDevice) {
        outError = L"转换 WinRT Direct3D 设备失败。";
        Stop();
        return false;
    }

    // Create GraphicsCaptureItem via interop factory (window or monitor)
    ComPtr<IGraphicsCaptureItemInterop> interop;
    hr = GetWinRtActivationFactory(apis, RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem, interop);
    if (FAILED(hr) || !interop) {
        outError = L"获取 Windows.Graphics.Capture 工厂失败（请确认系统版本 >= Win10 1903）。";
        Stop();
        return false;
    }

    if (cfg_.targetHwnd) {
        hr = interop->CreateForWindow(cfg_.targetHwnd, IID_PPV_ARGS(&impl->captureItem));
        if (FAILED(hr) || !impl->captureItem) {
            outError = L"无法捕获所选窗口（可能已关闭或受系统保护）。";
            Stop();
            return false;
        }
    } else if (cfg_.targetMonitor) {
        hr = interop->CreateForMonitor(cfg_.targetMonitor, IID_PPV_ARGS(&impl->captureItem));
        if (FAILED(hr) || !impl->captureItem) {
            outError = L"无法捕获所选显示器区域。";
            Stop();
            return false;
        }
    } else {
        outError = L"无效的录屏目标。";
        Stop();
        return false;
    }

    ABI::Windows::Graphics::SizeInt32 itemSize{};
    hr = impl->captureItem->get_Size(&itemSize);
    if (FAILED(hr) || itemSize.Width <= 0 || itemSize.Height <= 0) {
        outError = L"获取捕获目标尺寸失败。";
        Stop();
        return false;
    }
    impl->poolSize = itemSize;

    // Subscribe to target close notification with ref-counted self-contained handler
    impl->closedHandler.Attach(new ItemClosedHandler());
    if (SUCCEEDED(impl->captureItem->add_Closed(impl->closedHandler.Get(), &impl->closedToken))) {
        impl->hasClosedToken = true;
    }

    // CreateFreeThreaded avoids needing a DispatcherQueue on the recording thread
    ComPtr<WGC::IDirect3D11CaptureFramePoolStatics2> poolStatics2;
    hr = GetWinRtActivationFactory(apis, RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool, poolStatics2);
    if (FAILED(hr) || !poolStatics2) {
        outError = L"当前系统不支持免消息循环录屏帧池（需要 Windows 10 1903+）。";
        Stop();
        return false;
    }

    hr = poolStatics2->CreateFreeThreaded(
        impl->winrtDevice.Get(),
        WGDX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
        2,
        itemSize,
        &impl->framePool);
    if (FAILED(hr) || !impl->framePool) {
        outError = L"创建 WGC 帧池失败。";
        Stop();
        return false;
    }

    hr = impl->framePool->CreateCaptureSession(impl->captureItem.Get(), &impl->session);
    if (FAILED(hr) || !impl->session) {
        outError = L"创建 WGC 捕获会话失败。";
        Stop();
        return false;
    }

    // Optional Win10 2004 / Win11 enhancements: cursor toggle & hide yellow OS border
    ComPtr<WGC::IGraphicsCaptureSession2> session2;
    if (SUCCEEDED(impl->session.As(&session2)) && session2) {
        session2->put_IsCursorCaptureEnabled(cfg_.captureCursor ? TRUE : FALSE);
    }
    ComPtr<WGC::IGraphicsCaptureSession3> session3;
    if (SUCCEEDED(impl->session.As(&session3)) && session3) {
        session3->put_IsBorderRequired(FALSE);
    }

    hr = impl->session->StartCapture();
    if (FAILED(hr)) {
        outError = L"启动 WGC 屏幕捕获失败。";
        Stop();
        return false;
    }

    // Compute initial target output dimensions (aligned to even pixels for H.264 YUV420)
    if (cfg_.targetHwnd) {
        RECT crop = ComputeWindowVisualCrop(cfg_.targetHwnd, itemSize.Width, itemSize.Height);
        initOutW_ = crop.right - crop.left;
        initOutH_ = crop.bottom - crop.top;
    } else {
        RECT crop = ClampMonitorCrop(cfg_.cropRectInMonitor, itemSize.Width, itemSize.Height);
        initOutW_ = crop.right - crop.left;
        initOutH_ = crop.bottom - crop.top;
    }
    initOutW_ = std::max(64, initOutW_ & ~1);
    initOutH_ = std::max(64, initOutH_ & ~1);
    hasFrameYet_ = false;
    return true;
}

void WgcSource::Stop() {
    if (impl_) {
        if (impl_->hasClosedToken && impl_->captureItem) {
            impl_->captureItem->remove_Closed(impl_->closedToken);
            impl_->hasClosedToken = false;
        }
        if (impl_->session) {
            ComPtr<ABI::Windows::Foundation::IClosable> closable;
            if (SUCCEEDED(impl_->session.As(&closable)) && closable) closable->Close();
            impl_->session.Reset();
        }
        if (impl_->framePool) {
            ComPtr<ABI::Windows::Foundation::IClosable> closable;
            if (SUCCEEDED(impl_->framePool.As(&closable)) && closable) closable->Close();
            impl_->framePool.Reset();
        }
        impl_->closedHandler.Reset();
        impl_->captureItem.Reset();
        impl_->winrtDevice.Reset();
        delete impl_;
        impl_ = nullptr;
    }
    latestTex_.Reset();
    latestTexCapW_ = 0;
    latestTexCapH_ = 0;
    latestValidW_ = 0;
    latestValidH_ = 0;
    hasFrameYet_ = false;
    context_.Reset();
    device_.Reset();
}

bool WgcSource::AcquireLatestFrame(WgcFrameInfo& out) {
    out = WgcFrameInfo{};
    if (!impl_ || !impl_->framePool || !device_ || !context_) return false;

    if (IsTargetClosed()) {
        out.windowClosed = true;
        return false;
    }

    // Drain any queued WGC frames so we always encode the freshest frame and immediately free pool slots
    ComPtr<WGC::IDirect3D11CaptureFrame> newestFrame;
    ABI::Windows::Graphics::SizeInt32 newestSize{};
    for (int drain = 0; drain < 4; ++drain) {
        ComPtr<WGC::IDirect3D11CaptureFrame> frame;
        if (FAILED(impl_->framePool->TryGetNextFrame(&frame)) || !frame) {
            break;
        }
        ABI::Windows::Graphics::SizeInt32 sz{};
        if (SUCCEEDED(frame->get_ContentSize(&sz))) {
            newestSize = sz;
        }
        newestFrame = frame;
    }

    if (newestFrame) {
        ComPtr<WGD3D::IDirect3DSurface> surf;
        if (SUCCEEDED(newestFrame->get_Surface(&surf)) && surf) {
            ComPtr<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
            if (SUCCEEDED(surf.As(&access)) && access) {
                ComPtr<ID3D11Texture2D> srcTex;
                if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&srcTex))) && srcTex) {
                    D3D11_TEXTURE2D_DESC td{};
                    srcTex->GetDesc(&td);
                    const int validW = (newestSize.Width > 0)
                        ? std::min<int>(newestSize.Width, static_cast<int>(td.Width))
                        : static_cast<int>(td.Width);
                    const int validH = (newestSize.Height > 0)
                        ? std::min<int>(newestSize.Height, static_cast<int>(td.Height))
                        : static_cast<int>(td.Height);

                    if (validW >= 2 && validH >= 2) {
                        if (!cfg_.targetHwnd) {
                            // PERF-02: Region capture crops straight into a cropW x cropH owned GPU texture
                            // via CopySubresourceRegion instead of copying a full 4K monitor surface!
                            RECT mc = ClampMonitorCrop(cfg_.cropRectInMonitor, validW, validH);
                            const int cropW = mc.right - mc.left;
                            const int cropH = mc.bottom - mc.top;

                            if (!latestTex_ || latestTexCapW_ != cropW || latestTexCapH_ != cropH) {
                                D3D11_TEXTURE2D_DESC copyDesc{};
                                copyDesc.Width = static_cast<UINT>(cropW);
                                copyDesc.Height = static_cast<UINT>(cropH);
                                copyDesc.MipLevels = 1;
                                copyDesc.ArraySize = 1;
                                copyDesc.Format = td.Format;
                                copyDesc.SampleDesc.Count = 1;
                                copyDesc.Usage = D3D11_USAGE_DEFAULT;
                                copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                                latestTex_.Reset();
                                if (SUCCEEDED(device_->CreateTexture2D(&copyDesc, nullptr, &latestTex_)) && latestTex_) {
                                    latestTexCapW_ = cropW;
                                    latestTexCapH_ = cropH;
                                }
                            }
                            if (latestTex_) {
                                D3D11_BOX box{};
                                box.left   = static_cast<UINT>(mc.left);
                                box.top    = static_cast<UINT>(mc.top);
                                box.right  = static_cast<UINT>(mc.right);
                                box.bottom = static_cast<UINT>(mc.bottom);
                                box.front  = 0;
                                box.back   = 1;
                                context_->CopySubresourceRegion(latestTex_.Get(), 0, 0, 0, 0, srcTex.Get(), 0, &box);
                                latestValidW_ = cropW;
                                latestValidH_ = cropH;
                                hasFrameYet_ = true;
                                out.hasNewFrame = true;
                            }
                        } else {
                            // PERF-04 + BUG-13: Align window backing texture capacity to 128px blocks so live
                            // drag-resize doesn't churn latestTex_ & VideoProcessor 60x/sec, and track exact validW/H.
                            const int needCapW = (validW + 127) & ~127;
                            const int needCapH = (validH + 127) & ~127;
                            bool needRealloc = !latestTex_ ||
                                validW > latestTexCapW_ || validH > latestTexCapH_ ||
                                (latestTexCapW_ - needCapW >= 256) || (latestTexCapH_ - needCapH >= 256);
                            if (needRealloc) {
                                D3D11_TEXTURE2D_DESC copyDesc{};
                                copyDesc.Width = static_cast<UINT>(needCapW);
                                copyDesc.Height = static_cast<UINT>(needCapH);
                                copyDesc.MipLevels = 1;
                                copyDesc.ArraySize = 1;
                                copyDesc.Format = td.Format;
                                copyDesc.SampleDesc.Count = 1;
                                copyDesc.Usage = D3D11_USAGE_DEFAULT;
                                copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                                latestTex_.Reset();
                                if (SUCCEEDED(device_->CreateTexture2D(&copyDesc, nullptr, &latestTex_)) && latestTex_) {
                                    latestTexCapW_ = needCapW;
                                    latestTexCapH_ = needCapH;
                                }
                            }
                            if (latestTex_) {
                                D3D11_BOX box{};
                                box.left   = 0;
                                box.top    = 0;
                                box.right  = static_cast<UINT>(validW);
                                box.bottom = static_cast<UINT>(validH);
                                box.front  = 0;
                                box.back   = 1;
                                context_->CopySubresourceRegion(latestTex_.Get(), 0, 0, 0, 0, srcTex.Get(), 0, &box);
                                latestValidW_ = validW;
                                latestValidH_ = validH;
                                hasFrameYet_ = true;
                                out.hasNewFrame = true;
                            }
                        }
                    }

                    // Handle dynamic window/monitor resize seamlessly by recreating the WGC frame pool
                    if (newestSize.Width > 0 && newestSize.Height > 0 &&
                        (newestSize.Width != impl_->poolSize.Width || newestSize.Height != impl_->poolSize.Height)) {
                        impl_->poolSize = newestSize;
                        impl_->framePool->Recreate(
                            impl_->winrtDevice.Get(),
                            WGDX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                            2,
                            newestSize);
                    }
                }
            }
        }
        ComPtr<ABI::Windows::Foundation::IClosable> closable;
        if (SUCCEEDED(newestFrame.As(&closable)) && closable) closable->Close();
        newestFrame.Reset();
    }

    if (!hasFrameYet_ || !latestTex_ || latestValidW_ < 2 || latestValidH_ < 2) {
        return false;
    }

    out.texture = latestTex_.Get();
    out.texWidth = latestValidW_;
    out.texHeight = latestValidH_;

    if (cfg_.targetHwnd) {
        out.sourceCrop = ComputeWindowVisualCrop(cfg_.targetHwnd, latestValidW_, latestValidH_);
    } else {
        out.sourceCrop = RECT{ 0, 0, latestValidW_, latestValidH_ };
    }
    return true;
}

} // namespace dc
