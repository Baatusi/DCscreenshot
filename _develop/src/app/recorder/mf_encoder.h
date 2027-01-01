#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <vector>

struct IMFSinkWriter;
struct IMFDXGIDeviceManager;
struct IMFMediaBuffer;

namespace dc {

class MfMp4Encoder {
public:
    MfMp4Encoder();
    ~MfMp4Encoder();

    MfMp4Encoder(const MfMp4Encoder&) = delete;
    MfMp4Encoder& operator=(const MfMp4Encoder&) = delete;

    bool Start(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const std::wstring& outMp4Path,
        int width,
        int height,
        int fps,
        std::wstring& outError);

    // Converts GPU BGRA texture (cropped to srcCrop) -> NV12 and writes one H.264 frame.
    // Reuses cached NV12 output cleanly when !hasNewFrame and crop is unchanged (PERF-03).
    bool WriteFrame(
        ID3D11Texture2D* srcBgraTex,
        int srcTexW,
        int srcTexH,
        const RECT& srcCrop,
        bool hasNewFrame,
        LONGLONG sampleTime100ns,
        LONGLONG sampleDuration100ns);

    bool Finalize();
    void Abort();

    int OutputWidth() const { return outW_; }
    int OutputHeight() const { return outH_; }
    bool IsHardwareAccelerated() const { return useD3dManager_; }

private:
    bool AllocateNv12Pool(int count);
    bool InitVideoProcessor(int inW, int inH);
    bool InitSinkWriter(bool tryHardware);
    bool FallbackToSoftware();
    int PickFreeGpuSlot();
    bool ConvertBgraToNv12Gpu(ID3D11Texture2D* srcTex, int srcW, int srcH, const RECT& srcCrop, int slotIdx);
    bool ConvertBgraToNv12Cpu(ID3D11Texture2D* srcTex, int srcW, int srcH, const RECT& srcCrop, uint8_t* dstNv12);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;

    // GPU VideoProcessor (BGRA -> NV12 + crop + aspect-preserving scale)
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    int vpInW_ = 0;
    int vpInH_ = 0;

    // BUG-04: 6-slot NV12 render target pool for async HW H.264 MFTs (1 slot on SW fallback)
    static constexpr int kMaxNv12Slots = 6;
    int activeNv12Slots_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Tex_[kMaxNv12Slots];
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> nv12OutView_[kMaxNv12Slots];
    ULONG nv12IdleRefCount_[kMaxNv12Slots]{};
    int nextSlot_ = 0;

    // PERF-03: Static-frame NV12 reuse state
    int lastGpuSlot_ = -1;
    RECT lastSrcCrop_{};
    Microsoft::WRL::ComPtr<IMFMediaBuffer> cachedSwNv12Buf_;

    // BUG-16: ComPtr prevents raw-pointer ABA aliasing if source texture reallocates at same address
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cachedInTex_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> cachedInView_;

    // Staging textures only allocated if SW/CPU fallback path is needed
    Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12Staging_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bgraStaging_;
    int bgraStagingW_ = 0;
    int bgraStagingH_ = 0;

    // CPU fallback nearest-neighbour column map (byte offsets), rebuilt only when crop/dest width changes
    std::vector<int> cpuXMap_;
    int cpuXMapSrcW_ = 0;
    int cpuXMapDstW_ = 0;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    Microsoft::WRL::ComPtr<IMFSinkWriter> sinkWriter_;
    DWORD streamIndex_ = 0;

    std::wstring outPath_;
    int outW_ = 0;
    int outH_ = 0;
    int fps_ = 30;
    bool mfStarted_ = false;
    bool useD3dManager_ = false;
    bool hasVideoProcessor_ = false;
    bool finalized_ = false;
    uint64_t framesWritten_ = 0;
};

} // namespace dc
