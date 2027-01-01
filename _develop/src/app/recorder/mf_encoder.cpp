#include "mf_encoder.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace dc {

namespace {

using MFStartupFn = HRESULT(STDAPICALLTYPE*)(ULONG, DWORD);
using MFShutdownFn = HRESULT(STDAPICALLTYPE*)();
using MFCreateMediaTypeFn = HRESULT(STDAPICALLTYPE*)(IMFMediaType**);
using MFCreateSampleFn = HRESULT(STDAPICALLTYPE*)(IMFSample**);
using MFCreateDXGISurfaceBufferFn = HRESULT(STDAPICALLTYPE*)(REFIID, IUnknown*, UINT, BOOL, IMFMediaBuffer**);
using MFCreateDXGIDeviceManagerFn = HRESULT(STDAPICALLTYPE*)(UINT*, IMFDXGIDeviceManager**);
using MFCreateAttributesFn = HRESULT(STDAPICALLTYPE*)(IMFAttributes**, UINT32);
using MFCreateMemoryBufferFn = HRESULT(STDAPICALLTYPE*)(DWORD, IMFMediaBuffer**);
using MFCreateSinkWriterFromURLFn = HRESULT(STDAPICALLTYPE*)(LPCWSTR, IMFByteStream*, IMFAttributes*, IMFSinkWriter**);

struct MfApis {
    MFStartupFn startup = nullptr;
    MFShutdownFn shutdown = nullptr;
    MFCreateMediaTypeFn createMediaType = nullptr;
    MFCreateSampleFn createSample = nullptr;
    MFCreateDXGISurfaceBufferFn createDxgiSurfaceBuffer = nullptr;
    MFCreateDXGIDeviceManagerFn createDxgiDeviceManager = nullptr;
    MFCreateAttributesFn createAttributes = nullptr;
    MFCreateMemoryBufferFn createMemoryBuffer = nullptr;
    MFCreateSinkWriterFromURLFn createSinkWriterFromUrl = nullptr;
    bool loaded = false;
};

// Pin mfplat.dll & mfreadwrite.dll on first recording use so COM Release() never hits unloaded DLLs
const MfApis& GetMfApis() {
    static const MfApis apis = []() {
        MfApis a{};
        HMODULE hPlat = LoadLibraryW(L"mfplat.dll");
        HMODULE hRW   = LoadLibraryW(L"mfreadwrite.dll");
        if (hPlat) {
            a.startup                 = reinterpret_cast<MFStartupFn>(GetProcAddress(hPlat, "MFStartup"));
            a.shutdown                = reinterpret_cast<MFShutdownFn>(GetProcAddress(hPlat, "MFShutdown"));
            a.createMediaType         = reinterpret_cast<MFCreateMediaTypeFn>(GetProcAddress(hPlat, "MFCreateMediaType"));
            a.createSample            = reinterpret_cast<MFCreateSampleFn>(GetProcAddress(hPlat, "MFCreateSample"));
            a.createDxgiSurfaceBuffer = reinterpret_cast<MFCreateDXGISurfaceBufferFn>(GetProcAddress(hPlat, "MFCreateDXGISurfaceBuffer"));
            a.createDxgiDeviceManager = reinterpret_cast<MFCreateDXGIDeviceManagerFn>(GetProcAddress(hPlat, "MFCreateDXGIDeviceManager"));
            a.createAttributes        = reinterpret_cast<MFCreateAttributesFn>(GetProcAddress(hPlat, "MFCreateAttributes"));
            a.createMemoryBuffer      = reinterpret_cast<MFCreateMemoryBufferFn>(GetProcAddress(hPlat, "MFCreateMemoryBuffer"));
        }
        if (hRW) {
            a.createSinkWriterFromUrl = reinterpret_cast<MFCreateSinkWriterFromURLFn>(GetProcAddress(hRW, "MFCreateSinkWriterFromURL"));
        }
        a.loaded = (a.startup && a.shutdown && a.createMediaType && a.createSample &&
                    a.createDxgiSurfaceBuffer && a.createDxgiDeviceManager &&
                    a.createAttributes && a.createMemoryBuffer && a.createSinkWriterFromUrl);
        return a;
    }();
    return apis;
}

inline UINT64 PackUInt32Pair(UINT32 high, UINT32 low) {
    return (static_cast<UINT64>(high) << 32) | static_cast<UINT64>(low);
}

UINT32 ComputeTargetBitrate(int w, int h, int fps) {
    // Crisp UI/screen recording bitrate: ~0.15 bits/pixel/frame, clamped 2.5 Mbps .. 24 Mbps
    double bps = static_cast<double>(w) * static_cast<double>(h) * static_cast<double>(fps) * 0.15;
    if (bps < 2500000.0)  bps = 2500000.0;
    if (bps > 24000000.0) bps = 24000000.0;
    return static_cast<UINT32>(bps);
}

// Clamp source crop to valid texture bounds and trim 1px odd trailing pixels (BUG-06)
// so odd-sized windows/regions map 1:1 pixel-exact without full-frame bilinear blur or 2px black bar.
RECT NormalizeSourceCrop(const RECT& srcCrop, int srcW, int srcH, int fullW, int fullH, int outW, int outH) {
    int maxW = std::min(srcW, fullW);
    int maxH = std::min(srcH, fullH);
    RECT c{
        std::clamp<LONG>(srcCrop.left, 0, std::max(0, maxW - 2)),
        std::clamp<LONG>(srcCrop.top, 0, std::max(0, maxH - 2)),
        std::clamp<LONG>(srcCrop.right, 2, maxW),
        std::clamp<LONG>(srcCrop.bottom, 2, maxH)
    };
    if (c.right <= c.left || c.bottom <= c.top) {
        c = RECT{ 0, 0, maxW, maxH };
    }
    int cw = c.right - c.left;
    int ch = c.bottom - c.top;
    if (cw >= outW && cw - outW <= 1 && ch >= outH && ch - outH <= 1) {
        c.right = c.left + outW;
        c.bottom = c.top + outH;
    }
    return c;
}

RECT ComputeAspectFitDestRect(int srcW, int srcH, int dstW, int dstH) {
    if (srcW <= 0 || srcH <= 0 || (srcW == dstW && srcH == dstH)) {
        return RECT{ 0, 0, dstW, dstH };
    }
    double scaleX = static_cast<double>(dstW) / static_cast<double>(srcW);
    double scaleY = static_cast<double>(dstH) / static_cast<double>(srcH);
    double scale  = std::min(scaleX, scaleY);
    int fitW = std::clamp(static_cast<int>(srcW * scale + 0.5) & ~1, 2, dstW);
    int fitH = std::clamp(static_cast<int>(srcH * scale + 0.5) & ~1, 2, dstH);
    int ox = ((dstW - fitW) / 2) & ~1;
    int oy = ((dstH - fitH) / 2) & ~1;
    return RECT{ ox, oy, ox + fitW, oy + fitH };
}

} // namespace

MfMp4Encoder::MfMp4Encoder() = default;

MfMp4Encoder::~MfMp4Encoder() {
    Abort();
}

bool MfMp4Encoder::AllocateNv12Pool(int count) {
    for (int i = 0; i < kMaxNv12Slots; ++i) {
        nv12OutView_[i].Reset();
        nv12Tex_[i].Reset();
        nv12IdleRefCount_[i] = 0;
    }
    activeNv12Slots_ = 0;

    D3D11_TEXTURE2D_DESC nv12Desc{};
    nv12Desc.Width = static_cast<UINT>(outW_);
    nv12Desc.Height = static_cast<UINT>(outH_);
    nv12Desc.MipLevels = 1;
    nv12Desc.ArraySize = 1;
    nv12Desc.Format = DXGI_FORMAT_NV12;
    nv12Desc.SampleDesc.Count = 1;
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;
    nv12Desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    int clamped = std::clamp(count, 1, kMaxNv12Slots);
    for (int i = 0; i < clamped; ++i) {
        if (FAILED(device_->CreateTexture2D(&nv12Desc, nullptr, &nv12Tex_[i])) || !nv12Tex_[i]) {
            for (int j = 0; j < i; ++j) nv12Tex_[j].Reset();
            return false;
        }
    }
    activeNv12Slots_ = clamped;
    return true;
}

bool MfMp4Encoder::Start(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& outMp4Path,
    int width,
    int height,
    int fps,
    std::wstring& outError) {

    Abort();
    outError.clear();

    const auto& mf = GetMfApis();
    if (!mf.loaded) {
        outError = L"系统缺少 Windows Media Foundation 组件，无法编码 MP4。";
        return false;
    }

    if (!device || !context) {
        outError = L"录屏 D3D11 设备未就绪。";
        return false;
    }

    device_  = device;
    context_ = context;
    outPath_ = outMp4Path;
    outW_    = std::max(64, width & ~1);
    outH_    = std::max(64, height & ~1);
    fps_     = std::clamp(fps, 10, 60);
    finalized_ = false;
    framesWritten_ = 0;
    nextSlot_ = 0;
    lastGpuSlot_ = -1;
    lastSrcCrop_ = RECT{};

    HRESULT hr = mf.startup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        outError = L"初始化 Media Foundation 失败。";
        Abort();
        return false;
    }
    mfStarted_ = true;

    // Acquire D3D11 video interfaces for fast GPU BGRA -> NV12 conversion
    if (SUCCEEDED(device_.As(&videoDevice_)) && videoDevice_ &&
        SUCCEEDED(context_.As(&videoContext_)) && videoContext_) {
        hasVideoProcessor_ = AllocateNv12Pool(kMaxNv12Slots) && InitVideoProcessor(outW_, outH_);
    }

    // Try hardware-accelerated D3D11-aware SinkWriter first, then cleanly fall back to software H.264 MFT
    if (hasVideoProcessor_ && InitSinkWriter(true)) {
        useD3dManager_ = true;
        return true;
    }

    if (FallbackToSoftware()) {
        return true;
    }

    outError = L"初始化 H.264 MP4 编码器失败（请检查输出目录写权限或视频尺寸）。";
    Abort();
    // CreateSinkWriterFromURL may already have created an empty file before a later step failed
    DeleteFileW(outMp4Path.c_str());
    return false;
}

bool MfMp4Encoder::FallbackToSoftware() {
    sinkWriter_.Reset();
    dxgiManager_.Reset();
    cachedSwNv12Buf_.Reset();
    lastGpuSlot_ = -1;
    lastSrcCrop_ = RECT{};
    useD3dManager_ = false;

    // Remove partial file if hardware attempt created one
    DeleteFileW(outPath_.c_str());

    if (!InitSinkWriter(false)) {
        return false;
    }

    // On software path we only need 1 GPU NV12 render target (release slots 1..5 to save VRAM)
    if (hasVideoProcessor_) {
        for (int i = 1; i < activeNv12Slots_; ++i) {
            nv12OutView_[i].Reset();
            nv12Tex_[i].Reset();
            nv12IdleRefCount_[i] = 0;
        }
        activeNv12Slots_ = std::min(activeNv12Slots_, 1);
        nextSlot_ = 0;

        if (!nv12Staging_) {
            D3D11_TEXTURE2D_DESC stDesc{};
            stDesc.Width = static_cast<UINT>(outW_);
            stDesc.Height = static_cast<UINT>(outH_);
            stDesc.MipLevels = 1;
            stDesc.ArraySize = 1;
            stDesc.Format = DXGI_FORMAT_NV12;
            stDesc.SampleDesc.Count = 1;
            stDesc.Usage = D3D11_USAGE_STAGING;
            stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            device_->CreateTexture2D(&stDesc, nullptr, &nv12Staging_);
        }
    }
    return true;
}

bool MfMp4Encoder::InitVideoProcessor(int inW, int inH) {
    if (!videoDevice_ || !videoContext_ || inW <= 0 || inH <= 0 || activeNv12Slots_ <= 0) return false;
    if (vp_ && vpInW_ == inW && vpInH_ == inH) return true;

    cachedInView_.Reset();
    cachedInTex_.Reset();
    for (int i = 0; i < kMaxNv12Slots; ++i) {
        nv12OutView_[i].Reset();
        nv12IdleRefCount_[i] = 0;
    }
    vp_.Reset();
    vpEnum_.Reset();
    lastGpuSlot_ = -1;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth  = static_cast<UINT>(inW);
    desc.InputHeight = static_cast<UINT>(inH);
    desc.OutputWidth  = static_cast<UINT>(outW_);
    desc.OutputHeight = static_cast<UINT>(outH_);
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_)) || !vpEnum_) {
        return false;
    }
    if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_)) || !vp_) {
        vpEnum_.Reset();
        return false;
    }

    // BUG-14: Explicit full-range RGB 0..255 input -> BT.709 studio-range 16..235 NV12 output
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
    inCs.RGB_Range = 0; // Full range RGB (0..255)
    inCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &inCs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    outCs.YCbCr_Matrix = 1; // BT.709
    videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &outCs);

    D3D11_VIDEO_COLOR black{};
    black.RGBA = { 0.0f, 0.0f, 0.0f, 1.0f };
    videoContext_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), FALSE, &black);
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    for (int i = 0; i < activeNv12Slots_; ++i) {
        if (!nv12Tex_[i] ||
            FAILED(videoDevice_->CreateVideoProcessorOutputView(nv12Tex_[i].Get(), vpEnum_.Get(), &ovDesc, &nv12OutView_[i])) ||
            !nv12OutView_[i]) {
            vp_.Reset();
            vpEnum_.Reset();
            return false;
        }
        // Record idle COM refcount (owned by nv12Tex_[i] + nv12OutView_[i]) for BUG-04 async-busy detection
        nv12Tex_[i]->AddRef();
        nv12IdleRefCount_[i] = nv12Tex_[i]->Release();
    }

    vpInW_ = inW;
    vpInH_ = inH;
    return true;
}

int MfMp4Encoder::PickFreeGpuSlot() {
    if (activeNv12Slots_ <= 1) return 0;
    // Prefer an idle slot (refcount <= baseline, meaning async HW MFT has released it)
    for (int step = 0; step < activeNv12Slots_; ++step) {
        int idx = (nextSlot_ + step) % activeNv12Slots_;
        if (idx == lastGpuSlot_ && activeNv12Slots_ > 2) continue;
        nv12Tex_[idx]->AddRef();
        ULONG curRef = nv12Tex_[idx]->Release();
        if (curRef <= nv12IdleRefCount_[idx]) {
            nextSlot_ = (idx + 1) % activeNv12Slots_;
            return idx;
        }
    }
    // All slots still referenced by the async MFT: round-robin, but never overwrite the surface that was
    // handed to the encoder most recently (most likely still queued), which would tear that frame.
    int idx = nextSlot_;
    if (idx == lastGpuSlot_) idx = (idx + 1) % activeNv12Slots_;
    nextSlot_ = (idx + 1) % activeNv12Slots_;
    return idx;
}

bool MfMp4Encoder::InitSinkWriter(bool tryHardware) {
    sinkWriter_.Reset();
    dxgiManager_.Reset();

    const auto& mf = GetMfApis();

    ComPtr<IMFAttributes> attrs;
    if (FAILED(mf.createAttributes(&attrs, 4)) || !attrs) return false;

    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, tryHardware ? TRUE : FALSE);
    attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);

    if (tryHardware) {
        UINT resetToken = 0;
        if (FAILED(mf.createDxgiDeviceManager(&resetToken, &dxgiManager_)) || !dxgiManager_) {
            return false;
        }
        if (FAILED(dxgiManager_->ResetDevice(device_.Get(), resetToken))) {
            dxgiManager_.Reset();
            return false;
        }
        attrs->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, dxgiManager_.Get());
    }

    if (FAILED(mf.createSinkWriterFromUrl(outPath_.c_str(), nullptr, attrs.Get(), &sinkWriter_)) || !sinkWriter_) {
        dxgiManager_.Reset();
        return false;
    }

    // Configure H.264 output media type with complete BT.709 VUI color metadata (BUG-14)
    ComPtr<IMFMediaType> outType;
    if (FAILED(mf.createMediaType(&outType)) || !outType) return false;

    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, ComputeTargetBitrate(outW_, outH_, fps_));
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    outType->SetUINT64(MF_MT_FRAME_SIZE, PackUInt32Pair(static_cast<UINT32>(outW_), static_cast<UINT32>(outH_)));
    outType->SetUINT64(MF_MT_FRAME_RATE, PackUInt32Pair(static_cast<UINT32>(fps_), 1));
    outType->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, PackUInt32Pair(1, 1));
    outType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    outType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    outType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    outType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);

    if (FAILED(sinkWriter_->AddStream(outType.Get(), &streamIndex_))) {
        sinkWriter_.Reset();
        dxgiManager_.Reset();
        return false;
    }

    // Configure NV12 input media type
    ComPtr<IMFMediaType> inType;
    if (FAILED(mf.createMediaType(&inType)) || !inType) return false;

    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    inType->SetUINT64(MF_MT_FRAME_SIZE, PackUInt32Pair(static_cast<UINT32>(outW_), static_cast<UINT32>(outH_)));
    inType->SetUINT64(MF_MT_FRAME_RATE, PackUInt32Pair(static_cast<UINT32>(fps_), 1));
    inType->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, PackUInt32Pair(1, 1));
    inType->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(outW_));
    inType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    inType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    inType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    inType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);

    if (FAILED(sinkWriter_->SetInputMediaType(streamIndex_, inType.Get(), nullptr))) {
        sinkWriter_.Reset();
        dxgiManager_.Reset();
        return false;
    }

    if (FAILED(sinkWriter_->BeginWriting())) {
        sinkWriter_.Reset();
        dxgiManager_.Reset();
        return false;
    }

    return true;
}

bool MfMp4Encoder::ConvertBgraToNv12Gpu(ID3D11Texture2D* srcTex, int srcW, int srcH, const RECT& srcCrop, int slotIdx) {
    if (!hasVideoProcessor_ || !srcTex || slotIdx < 0 || slotIdx >= activeNv12Slots_) return false;

    D3D11_TEXTURE2D_DESC td{};
    srcTex->GetDesc(&td);
    int fullW = static_cast<int>(td.Width);
    int fullH = static_cast<int>(td.Height);

    if (!InitVideoProcessor(fullW, fullH)) return false;

    if (cachedInTex_.Get() != srcTex || !cachedInView_) {
        cachedInView_.Reset();
        cachedInTex_.Reset();
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
        ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        if (FAILED(videoDevice_->CreateVideoProcessorInputView(srcTex, vpEnum_.Get(), &ivDesc, &cachedInView_)) || !cachedInView_) {
            return false;
        }
        cachedInTex_ = srcTex;
    }

    RECT clampedSrc = NormalizeSourceCrop(srcCrop, srcW, srcH, fullW, fullH, outW_, outH_);
    RECT dstRect = ComputeAspectFitDestRect(
        clampedSrc.right - clampedSrc.left,
        clampedSrc.bottom - clampedSrc.top,
        outW_, outH_);
    RECT targetRect{ 0, 0, outW_, outH_ };

    videoContext_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &clampedSrc);
    videoContext_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dstRect);
    videoContext_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &targetRect);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = cachedInView_.Get();

    HRESULT hr = videoContext_->VideoProcessorBlt(vp_.Get(), nv12OutView_[slotIdx].Get(), 0, 1, &stream);
    return SUCCEEDED(hr);
}

#pragma optimize("t", on)
bool MfMp4Encoder::ConvertBgraToNv12Cpu(ID3D11Texture2D* srcTex, int srcW, int srcH, const RECT& srcCrop, uint8_t* dstNv12) {
    if (!srcTex || !dstNv12) return false;
    D3D11_TEXTURE2D_DESC td{};
    srcTex->GetDesc(&td);
    const int fullW = static_cast<int>(td.Width);
    const int fullH = static_cast<int>(td.Height);

    RECT clampedSrc = NormalizeSourceCrop(srcCrop, srcW, srcH, fullW, fullH, outW_, outH_);
    const int cropW = clampedSrc.right - clampedSrc.left;
    const int cropH = clampedSrc.bottom - clampedSrc.top;
    if (cropW < 2 || cropH < 2) return false;

    if (!bgraStaging_ || bgraStagingW_ != cropW || bgraStagingH_ != cropH) {
        D3D11_TEXTURE2D_DESC st{};
        st.Width = static_cast<UINT>(cropW);
        st.Height = static_cast<UINT>(cropH);
        st.MipLevels = 1;
        st.ArraySize = 1;
        st.Format = td.Format;
        st.SampleDesc.Count = 1;
        st.Usage = D3D11_USAGE_STAGING;
        st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bgraStaging_.Reset();
        if (FAILED(device_->CreateTexture2D(&st, nullptr, &bgraStaging_)) || !bgraStaging_) {
            return false;
        }
        bgraStagingW_ = cropW;
        bgraStagingH_ = cropH;
    }

    D3D11_BOX box{};
    box.left   = static_cast<UINT>(clampedSrc.left);
    box.top    = static_cast<UINT>(clampedSrc.top);
    box.right  = static_cast<UINT>(clampedSrc.right);
    box.bottom = static_cast<UINT>(clampedSrc.bottom);
    box.front  = 0;
    box.back   = 1;
    context_->CopySubresourceRegion(bgraStaging_.Get(), 0, 0, 0, 0, srcTex, 0, &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(bgraStaging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    uint8_t* yPlane  = dstNv12;
    uint8_t* uvPlane = dstNv12 + static_cast<size_t>(outW_) * static_cast<size_t>(outH_);
    const uint8_t* srcBase = static_cast<const uint8_t*>(mapped.pData);

    // BUG-13: Aspect-preserving letterbox (studio black Y=16, UV=128) + balanced BT.709 Cb weights
    RECT dstRect = ComputeAspectFitDestRect(cropW, cropH, outW_, outH_);
    const int dstW = dstRect.right - dstRect.left;
    const int dstH = dstRect.bottom - dstRect.top;
    if (dstRect.left > 0 || dstRect.top > 0 || dstRect.right < outW_ || dstRect.bottom < outH_) {
        std::memset(yPlane, 16, static_cast<size_t>(outW_) * static_cast<size_t>(outH_));
        std::memset(uvPlane, 128, static_cast<size_t>(outW_) * static_cast<size_t>(outH_ / 2));
    }

    // PERF: Cache the nearest-neighbour column map (byte offsets) so the inner loop has no integer divisions
    if (cpuXMapSrcW_ != cropW || cpuXMapDstW_ != dstW || static_cast<int>(cpuXMap_.size()) != dstW) {
        cpuXMap_.resize(static_cast<size_t>(dstW));
        for (int dx = 0; dx < dstW; ++dx) {
            cpuXMap_[static_cast<size_t>(dx)] = ((dx * cropW) / dstW) * 4;
        }
        cpuXMapSrcW_ = cropW;
        cpuXMapDstW_ = dstW;
    }
    const int* xMap = cpuXMap_.data();

    auto lumaOf = [](int r, int g, int b) {
        return std::clamp(((47 * r + 157 * g + 16 * b + 128) >> 8) + 16, 16, 235);
    };

    // dstRect origin and size are always even (ComputeAspectFitDestRect), so process 2x2 blocks:
    // 4 luma samples + 1 chroma sample averaged over the block (avoids point-sampled chroma aliasing on text).
    for (int dy = 0; dy + 1 < dstH; dy += 2) {
        const int outY = dstRect.top + dy;
        const uint8_t* sRow0 = srcBase + static_cast<size_t>((dy * cropH) / dstH) * mapped.RowPitch;
        const uint8_t* sRow1 = srcBase + static_cast<size_t>(((dy + 1) * cropH) / dstH) * mapped.RowPitch;
        uint8_t* yRow0 = yPlane + static_cast<size_t>(outY) * outW_ + dstRect.left;
        uint8_t* yRow1 = yRow0 + outW_;
        uint8_t* uvRow = uvPlane + static_cast<size_t>(outY / 2) * outW_ + dstRect.left;

        for (int dx = 0; dx + 1 < dstW; dx += 2) {
            const uint8_t* p00 = sRow0 + xMap[dx];
            const uint8_t* p01 = sRow0 + xMap[dx + 1];
            const uint8_t* p10 = sRow1 + xMap[dx];
            const uint8_t* p11 = sRow1 + xMap[dx + 1];

            yRow0[dx]     = static_cast<uint8_t>(lumaOf(p00[2], p00[1], p00[0]));
            yRow0[dx + 1] = static_cast<uint8_t>(lumaOf(p01[2], p01[1], p01[0]));
            yRow1[dx]     = static_cast<uint8_t>(lumaOf(p10[2], p10[1], p10[0]));
            yRow1[dx + 1] = static_cast<uint8_t>(lumaOf(p11[2], p11[1], p11[0]));

            const int b = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            const int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            const int r = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            const int uVal = ((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128;
            const int vVal = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
            uvRow[dx + 0] = static_cast<uint8_t>(std::clamp(uVal, 16, 240));
            uvRow[dx + 1] = static_cast<uint8_t>(std::clamp(vVal, 16, 240));
        }
    }

    context_->Unmap(bgraStaging_.Get(), 0);
    return true;
}
#pragma optimize("", on)

bool MfMp4Encoder::WriteFrame(
    ID3D11Texture2D* srcBgraTex,
    int srcTexW,
    int srcTexH,
    const RECT& srcCrop,
    bool hasNewFrame,
    LONGLONG sampleTime100ns,
    LONGLONG sampleDuration100ns) {

    if (!sinkWriter_ || !srcBgraTex) return false;
    const auto& mf = GetMfApis();
    const DWORD nv12Bytes = static_cast<DWORD>(outW_ * outH_ * 3 / 2);

    // Allow at most 1 transparent runtime HW->SW retry on Frame 0 (BUG-07)
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool canReuseStatic = (!hasNewFrame && framesWritten_ > 0 && EqualRect(&srcCrop, &lastSrcCrop_));
        ComPtr<IMFMediaBuffer> mediaBuf;
        bool buildOk = false;

        if (useD3dManager_) {
            int slot = -1;
            if (canReuseStatic && lastGpuSlot_ >= 0 && lastGpuSlot_ < activeNv12Slots_) {
                // PERF-03: Static frame reuses already-converted GPU NV12 surface (zero VideoProcessorBlt)
                slot = lastGpuSlot_;
                buildOk = true;
            } else {
                slot = PickFreeGpuSlot();
                if (ConvertBgraToNv12Gpu(srcBgraTex, srcTexW, srcTexH, srcCrop, slot)) {
                    lastGpuSlot_ = slot;
                    lastSrcCrop_ = srcCrop;
                    buildOk = true;
                }
            }
            if (buildOk) {
                if (SUCCEEDED(mf.createDxgiSurfaceBuffer(__uuidof(ID3D11Texture2D), nv12Tex_[slot].Get(), 0, FALSE, &mediaBuf)) && mediaBuf) {
                    ComPtr<IMF2DBuffer> buf2d;
                    DWORD contigLen = nv12Bytes;
                    if (SUCCEEDED(mediaBuf.As(&buf2d)) && buf2d) {
                        buf2d->GetContiguousLength(&contigLen);
                    }
                    mediaBuf->SetCurrentLength(contigLen);
                } else {
                    buildOk = false;
                }
            }
        } else {
            if (canReuseStatic && cachedSwNv12Buf_) {
                // PERF-03: Static frame reuses read-only cached NV12 memory buffer (zero GPU readback / CPU work)
                mediaBuf = cachedSwNv12Buf_;
                buildOk = true;
            } else {
                if (SUCCEEDED(mf.createMemoryBuffer(nv12Bytes, &mediaBuf)) && mediaBuf) {
                    BYTE* dstPtr = nullptr;
                    DWORD maxLen = 0;
                    if (SUCCEEDED(mediaBuf->Lock(&dstPtr, &maxLen, nullptr)) && dstPtr && maxLen >= nv12Bytes) {
                        bool converted = false;
                        if (hasVideoProcessor_ && nv12Staging_ && ConvertBgraToNv12Gpu(srcBgraTex, srcTexW, srcTexH, srcCrop, 0)) {
                            context_->CopyResource(nv12Staging_.Get(), nv12Tex_[0].Get());
                            D3D11_MAPPED_SUBRESOURCE mapped{};
                            if (SUCCEEDED(context_->Map(nv12Staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                                const uint8_t* srcY = static_cast<const uint8_t*>(mapped.pData);
                                for (int y = 0; y < outH_; ++y) {
                                    std::memcpy(dstPtr + static_cast<size_t>(y) * outW_, srcY + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(outW_));
                                }
                                const uint8_t* srcUV = srcY + static_cast<size_t>(outH_) * mapped.RowPitch;
                                uint8_t* dstUV = dstPtr + static_cast<size_t>(outW_) * outH_;
                                for (int y = 0; y < outH_ / 2; ++y) {
                                    std::memcpy(dstUV + static_cast<size_t>(y) * outW_, srcUV + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(outW_));
                                }
                                context_->Unmap(nv12Staging_.Get(), 0);
                                converted = true;
                            }
                        }
                        if (!converted) {
                            converted = ConvertBgraToNv12Cpu(srcBgraTex, srcTexW, srcTexH, srcCrop, dstPtr);
                        }
                        mediaBuf->Unlock();
                        if (converted) {
                            mediaBuf->SetCurrentLength(nv12Bytes);
                            cachedSwNv12Buf_ = mediaBuf;
                            lastSrcCrop_ = srcCrop;
                            buildOk = true;
                        }
                    }
                }
            }
        }

        if (buildOk && mediaBuf) {
            ComPtr<IMFSample> sample;
            if (SUCCEEDED(mf.createSample(&sample)) && sample) {
                sample->AddBuffer(mediaBuf.Get());
                sample->SetSampleTime(sampleTime100ns);
                sample->SetSampleDuration(sampleDuration100ns);

                if (SUCCEEDED(sinkWriter_->WriteSample(streamIndex_, sample.Get()))) {
                    ++framesWritten_;
                    return true;
                }
            }
        }

        // BUG-07: If hardware MFT fails on the very first frame (e.g. session cap / hybrid GPU mismatch),
        // seamlessly fall back to software H.264 MFT and retry Frame 0 once!
        if (attempt == 0 && useD3dManager_ && framesWritten_ == 0 && FallbackToSoftware()) {
            continue;
        }
        return false;
    }
    return false;
}

bool MfMp4Encoder::Finalize() {
    if (finalized_) return true;
    bool ok = false;
    if (sinkWriter_) {
        HRESULT hr = sinkWriter_->Finalize();
        ok = SUCCEEDED(hr) && (framesWritten_ > 0);
        sinkWriter_.Reset();
    }
    finalized_ = true;
    Abort();
    return ok;
}

void MfMp4Encoder::Abort() {
    sinkWriter_.Reset();
    dxgiManager_.Reset();
    cachedSwNv12Buf_.Reset();
    cachedInView_.Reset();
    cachedInTex_.Reset();
    for (int i = 0; i < kMaxNv12Slots; ++i) {
        nv12OutView_[i].Reset();
        nv12Tex_[i].Reset();
        nv12IdleRefCount_[i] = 0;
    }
    activeNv12Slots_ = 0;
    lastGpuSlot_ = -1;
    lastSrcCrop_ = RECT{};
    nv12Staging_.Reset();
    bgraStaging_.Reset();
    bgraStagingW_ = 0;
    bgraStagingH_ = 0;
    cpuXMap_.clear();
    cpuXMapSrcW_ = 0;
    cpuXMapDstW_ = 0;
    vp_.Reset();
    vpEnum_.Reset();
    vpInW_ = 0;
    vpInH_ = 0;
    videoContext_.Reset();
    videoDevice_.Reset();
    context_.Reset();
    device_.Reset();
    hasVideoProcessor_ = false;
    useD3dManager_ = false;

    if (mfStarted_) {
        const auto& mf = GetMfApis();
        if (mf.shutdown) mf.shutdown();
        mfStarted_ = false;
    }
}

} // namespace dc
