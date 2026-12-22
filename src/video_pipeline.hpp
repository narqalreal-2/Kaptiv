#pragma once

#include "common.hpp"

#include <unknwn.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif

#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <array>
#include <atomic>
#include <functional>
#include <mutex>

namespace kaptiv {

class VideoPipeline {
public:
    using FrameCallback = std::function<void(ID3D11Texture2D* nv12Texture, int64_t captureTimeHns)>;
    using ClosedCallback = std::function<void()>;

    VideoPipeline() = default;
    ~VideoPipeline();

    VideoPipeline(const VideoPipeline&) = delete;
    VideoPipeline& operator=(const VideoPipeline&) = delete;

    // D3D11 cihazı + NV12 GPU havuzu + WGC yakalama oturumu başlatır
    HRESULT Initialize(
        const CaptureSource& source,
        uint32_t outWidth,
        uint32_t outHeight,
        uint32_t fps,
        const MasterClock& clock,
        FrameCallback onFrame,
        ClosedCallback onClosed,
        std::wstring& outError);

    void Start();
    void RequestStop() noexcept { active_.store(false, std::memory_order_release); }
    void StopCapture();
    void Stop();

    ID3D11Device* GetD3DDevice() const noexcept { return d3dDevice_.Get(); }
    ID3D11DeviceContext* GetD3DContext() const noexcept { return d3dContext_.Get(); }
    uint32_t OutputWidth() const noexcept { return outWidth_; }
    uint32_t OutputHeight() const noexcept { return outHeight_; }

private:
    static constexpr size_t kPoolSize = 24;

    struct OutputSlot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> outputView;
    };

    HRESULT CreateD3DDevice(std::wstring& outError);
    HRESULT CreateNv12Pool(std::wstring& outError);
    HRESULT EnsureVideoProcessor(uint32_t inW, uint32_t inH, uint32_t contentW, uint32_t contentH);
    HRESULT CreateCaptureItem(const CaptureSource& source, std::wstring& outError);

    void OnFrameArrived(
        const winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool& sender,
        const winrt::Windows::Foundation::IInspectable& args);

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> fallbackBgraTex_;

    std::array<OutputSlot, kPoolSize> nv12Pool_{};
    size_t poolIndex_ = 0;

    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtDevice_{ nullptr };
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem captureItem_{ nullptr };
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool_{ nullptr };
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{ nullptr };
    winrt::event_token frameArrivedToken_{};
    winrt::event_token closedToken_{};
    winrt::Windows::Graphics::SizeInt32 lastPoolSize_{ 0, 0 };

    uint32_t outWidth_ = 0;
    uint32_t outHeight_ = 0;
    uint32_t fps_ = 60;
    uint32_t vpInWidth_ = 0;
    uint32_t vpInHeight_ = 0;
    uint32_t vpContentW_ = 0;
    uint32_t vpContentH_ = 0;

    const MasterClock* clock_ = nullptr;
    FrameCallback onFrame_;
    ClosedCallback onClosed_;

    std::atomic<bool> active_{ false };
    std::mutex callbackMutex_;
};

} // namespace kaptiv
