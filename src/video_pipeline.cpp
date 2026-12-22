#include "video_pipeline.hpp"
#include "webcam_pipeline.hpp"
#include "pip_shaders.hpp"

#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

namespace kaptiv {

namespace {

BOOL CALLBACK MonitorEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* list = reinterpret_cast<std::vector<CaptureSource>*>(lParam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) {
        return TRUE;
    }

    const uint32_t w = static_cast<uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
    const uint32_t h = static_cast<uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);

    CaptureSource src{};
    src.type = CaptureSourceType::Monitor;
    src.monitor = hMon;
    src.width = w;
    src.height = h;

    wchar_t buf[160]{};
    swprintf_s(buf, L"[Monitör %zu]%s %ux%u",
        list->size() + 1,
        (mi.dwFlags & MONITORINFOF_PRIMARY) ? L" (Birincil)" : L"",
        w, h);
    src.label = buf;
    list->push_back(std::move(src));
    return TRUE;
}

struct WindowEnumCtx {
    HWND excludeSelf = nullptr;
    std::vector<CaptureSource>* list = nullptr;
};

BOOL CALLBACK WindowEnumProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<WindowEnumCtx*>(lParam);
    if (hwnd == ctx->excludeSelf || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) && !(exStyle & WS_EX_APPWINDOW)) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    const int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen <= 0) {
        return TRUE;
    }

    RECT rc{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        GetWindowRect(hwnd, &rc);
    }
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < 64 || h < 64) {
        return TRUE;
    }

    std::wstring title(static_cast<size_t>(titleLen), L'\0');
    GetWindowTextW(hwnd, title.data(), titleLen + 1);
    if (title == L"Program Manager") {
        return TRUE;
    }

    if (title.size() > 56) {
        title.resize(53);
        title += L"...";
    }

    CaptureSource src{};
    src.type = CaptureSourceType::Window;
    src.window = hwnd;
    src.width = static_cast<uint32_t>(w);
    src.height = static_cast<uint32_t>(h);
    src.label = L"[Pencere] " + title;
    ctx->list->push_back(std::move(src));
    return TRUE;
}

} // namespace

std::vector<CaptureSource> EnumerateCaptureSources(HWND excludeSelf) {
    std::vector<CaptureSource> sources;
    EnumDisplayMonitors(nullptr, nullptr, MonitorEnumProc, reinterpret_cast<LPARAM>(&sources));

    WindowEnumCtx ctx{ excludeSelf, &sources };
    EnumWindows(WindowEnumProc, reinterpret_cast<LPARAM>(&ctx));
    return sources;
}

VideoPipeline::~VideoPipeline() {
    Stop();
}

HRESULT VideoPipeline::Initialize(
    const CaptureSource& source,
    uint32_t outWidth,
    uint32_t outHeight,
    uint32_t fps,
    const MasterClock& clock,
    FrameCallback onFrame,
    ClosedCallback onClosed,
    std::wstring& outError)
{
    Stop();

    clock_ = &clock;
    onFrame_ = std::move(onFrame);
    onClosed_ = std::move(onClosed);
    fps_ = std::max(1u, fps);

    HRESULT hr = CreateD3DDevice(outError);
    if (FAILED(hr)) return hr;

    hr = CreateCaptureItem(source, outError);
    if (FAILED(hr)) return hr;

    const auto itemSize = captureItem_.Size();
    const uint32_t srcW = itemSize.Width > 0 ? static_cast<uint32_t>(itemSize.Width) : source.width;
    const uint32_t srcH = itemSize.Height > 0 ? static_cast<uint32_t>(itemSize.Height) : source.height;

    outWidth_ = MakeEven(outWidth > 0 ? outWidth : srcW);
    outHeight_ = MakeEven(outHeight > 0 ? outHeight : srcH);

    hr = CreateNv12Pool(outError);
    if (FAILED(hr)) return hr;

    try {
        lastPoolSize_ = itemSize;
        framePool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            winrtDevice_,
            wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            3,
            lastPoolSize_);

        session_ = framePool_.CreateCaptureSession(captureItem_);

        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession",
                L"IsCursorCaptureEnabled"))
        {
            session_.IsCursorCaptureEnabled(true);
        }

        frameArrivedToken_ = framePool_.FrameArrived(
            { this, &VideoPipeline::OnFrameArrived });

        closedToken_ = captureItem_.Closed([this](auto const&, auto const&) {
            if (active_.load(std::memory_order_acquire) && onClosed_) {
                onClosed_();
            }
        });
    } catch (const winrt::hresult_error& e) {
        outError = FormatHrError(L"WGC yakalama oturumu oluşturulamadı", e.code());
        return e.code();
    }

    return S_OK;
}

void VideoPipeline::Start() {
    active_.store(true, std::memory_order_release);
    if (session_) {
        session_.StartCapture();
    }
}

void VideoPipeline::StopCapture() {
    active_.store(false, std::memory_order_release);

    try {
        if (framePool_ && frameArrivedToken_.value != 0) {
            framePool_.FrameArrived(frameArrivedToken_);
        }
    } catch (...) {}
    frameArrivedToken_ = {};

    try {
        if (captureItem_ && closedToken_.value != 0) {
            captureItem_.Closed(closedToken_);
        }
    } catch (...) {}
    closedToken_ = {};

    // Çalışmakta olan son FrameArrived çağrısının bitmesini bekle
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
    }

    try {
        if (session_) {
            session_.Close();
        }
    } catch (...) {}
    session_ = nullptr;

    try {
        if (framePool_) {
            framePool_.Close();
        }
    } catch (...) {}
    framePool_ = nullptr;

    captureItem_ = nullptr;
    winrtDevice_ = nullptr;
}

void VideoPipeline::Stop() {
    StopCapture();

    if (d3dContext_) {
        d3dContext_->ClearState();
        d3dContext_->Flush();
    }

    vp_.Reset();
    vpEnum_.Reset();
    fallbackBgraTex_.Reset();
    pipConstBuf_.Reset();
    pipRast_.Reset();
    pipBlend_.Reset();
    pipSampler_.Reset();
    pipPs_.Reset();
    pipVs_.Reset();
    compositedRtv_.Reset();
    compositedBgraTex_.Reset();
    webcamSrv_.Reset();
    webcamTex_.Reset();
    webcamStagingBuf_.clear();
    webcamStagingBuf_.shrink_to_fit();
    webcam_ = nullptr;
    lastWebcamSeq_ = 0;
    hasUploadedWebcamFrame_ = false;
    webcamTexW_ = 0;
    webcamTexH_ = 0;
    for (auto& slot : nv12Pool_) {
        slot.outputView.Reset();
        slot.texture.Reset();
    }
    videoContext_.Reset();
    videoDevice_.Reset();
    d3dContext_.Reset();
    d3dDevice_.Reset();

    vpInWidth_ = 0;
    vpInHeight_ = 0;
    vpContentW_ = 0;
    vpContentH_ = 0;
}

HRESULT VideoPipeline::CreateD3DDevice(std::wstring& outError) {
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };

    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &d3dDevice_,
        nullptr,
        &d3dContext_);

    if (FAILED(hr)) {
        outError = FormatHrError(L"Donanım D3D11 cihazı oluşturulamadı", hr);
        return hr;
    }

    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(d3dDevice_.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }

    hr = d3dDevice_.As(&videoDevice_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"ID3D11VideoDevice alınamadı", hr);
        return hr;
    }

    hr = d3dContext_.As(&videoContext_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"ID3D11VideoContext alınamadı", hr);
        return hr;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    hr = d3dDevice_.As(&dxgiDevice);
    if (FAILED(hr)) {
        outError = FormatHrError(L"IDXGIDevice alınamadı", hr);
        return hr;
    }

    winrt::com_ptr<::IInspectable> inspectable;
    hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.put());
    if (FAILED(hr)) {
        outError = FormatHrError(L"WinRT Direct3D cihaz köprüsü oluşturulamadı", hr);
        return hr;
    }

    winrtDevice_ = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();
    return S_OK;
}

HRESULT VideoPipeline::CreateCaptureItem(const CaptureSource& source, std::wstring& outError) {
    try {
        auto factory = winrt::get_activation_factory<
            wgc::GraphicsCaptureItem,
            IGraphicsCaptureItemInterop>();

        HRESULT hr = S_OK;
        if (source.type == CaptureSourceType::Monitor) {
            hr = factory->CreateForMonitor(
                source.monitor,
                winrt::guid_of<wgc::IGraphicsCaptureItem>(),
                winrt::put_abi(captureItem_));
        } else {
            hr = factory->CreateForWindow(
                source.window,
                winrt::guid_of<wgc::IGraphicsCaptureItem>(),
                winrt::put_abi(captureItem_));
        }

        if (FAILED(hr) || !captureItem_) {
            outError = FormatHrError(L"Seçilen ekran/pencere için WGC hedefi oluşturulamadı", hr);
            return FAILED(hr) ? hr : E_FAIL;
        }
    } catch (const winrt::hresult_error& e) {
        outError = FormatHrError(L"WGC GraphicsCaptureItem hatası", e.code());
        return e.code();
    }

    return S_OK;
}

HRESULT VideoPipeline::CreateNv12Pool(std::wstring& outError) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = outWidth_;
    desc.Height = outHeight_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovDesc.Texture2D.MipSlice = 0;

    // VideoProcessorEnumerator önce örnek bir içerikle oluşturulup çıktı görünümü bağlanır
    HRESULT hr = EnsureVideoProcessor(outWidth_, outHeight_, outWidth_, outHeight_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"GPU VideoProcessor oluşturulamadı", hr);
        return hr;
    }

    for (auto& slot : nv12Pool_) {
        hr = d3dDevice_->CreateTexture2D(&desc, nullptr, &slot.texture);
        if (FAILED(hr)) {
            outError = FormatHrError(L"NV12 GPU dokusu oluşturulamadı", hr);
            return hr;
        }

        hr = videoDevice_->CreateVideoProcessorOutputView(
            slot.texture.Get(),
            vpEnum_.Get(),
            &ovDesc,
            &slot.outputView);
        if (FAILED(hr)) {
            outError = FormatHrError(L"NV12 VideoProcessorOutputView oluşturulamadı", hr);
            return hr;
        }
    }

    poolIndex_ = 0;
    return S_OK;
}

HRESULT VideoPipeline::EnsureVideoProcessor(
    uint32_t inW, uint32_t inH, uint32_t contentW, uint32_t contentH)
{
    if (vp_ && vpInWidth_ == inW && vpInHeight_ == inH &&
        vpContentW_ == contentW && vpContentH_ == contentH)
    {
        return S_OK;
    }

    const bool recreateEnum = (!vpEnum_ || vpInWidth_ != inW || vpInHeight_ != inH);

    if (recreateEnum) {
        vp_.Reset();
        vpEnum_.Reset();

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
        contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        contentDesc.InputFrameRate = { fps_, 1 };
        contentDesc.InputWidth = inW;
        contentDesc.InputHeight = inH;
        contentDesc.OutputFrameRate = { fps_, 1 };
        contentDesc.OutputWidth = outWidth_;
        contentDesc.OutputHeight = outHeight_;
        contentDesc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

        HRESULT hr = videoDevice_->CreateVideoProcessorEnumerator(&contentDesc, &vpEnum_);
        if (FAILED(hr)) return hr;

        hr = videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_);
        if (FAILED(hr)) return hr;

        // Mevcut NV12 havuzunun OutputView'larını yeni enumerator ile yenile
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
        ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovDesc.Texture2D.MipSlice = 0;
        for (auto& slot : nv12Pool_) {
            if (slot.texture) {
                slot.outputView.Reset();
                hr = videoDevice_->CreateVideoProcessorOutputView(
                    slot.texture.Get(), vpEnum_.Get(), &ovDesc, &slot.outputView);
                if (FAILED(hr)) return hr;
            }
        }

        // Giriş: Full-range RGB, Çıkış: BT.709 Studio-range YCbCr (NV12)
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
        inCs.Usage = 0;
        inCs.RGB_Range = 0; // Full (0-255)
        inCs.YCbCr_Matrix = 1; // BT.709
        inCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &inCs);

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
        outCs.Usage = 0;
        outCs.RGB_Range = 0;
        outCs.YCbCr_Matrix = 1; // BT.709
        outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &outCs);

        D3D11_VIDEO_COLOR bg{};
        bg.RGBA = { 0.0f, 0.0f, 0.0f, 1.0f };
        videoContext_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), FALSE, &bg);
        videoContext_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(), 0, FALSE);
    }

    // En-boy oranını koruyan letterbox/pillarbox hedef dikdörtgeni
    const double srcAspect = static_cast<double>(contentW) / static_cast<double>(contentH);
    const double dstAspect = static_cast<double>(outWidth_) / static_cast<double>(outHeight_);

    LONG dstW = static_cast<LONG>(outWidth_);
    LONG dstH = static_cast<LONG>(outHeight_);
    if (srcAspect > dstAspect) {
        dstH = std::max<LONG>(2, static_cast<LONG>(std::lround(outWidth_ / srcAspect)) & ~1L);
    } else if (srcAspect < dstAspect) {
        dstW = std::max<LONG>(2, static_cast<LONG>(std::lround(outHeight_ * srcAspect)) & ~1L);
    }
    const LONG dstX = (static_cast<LONG>(outWidth_) - dstW) / 2;
    const LONG dstY = (static_cast<LONG>(outHeight_) - dstH) / 2;

    const RECT srcRect{ 0, 0, static_cast<LONG>(contentW), static_cast<LONG>(contentH) };
    const RECT dstRect{ dstX, dstY, dstX + dstW, dstY + dstH };
    const RECT targetRect{ 0, 0, static_cast<LONG>(outWidth_), static_cast<LONG>(outHeight_) };

    videoContext_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &srcRect);
    videoContext_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dstRect);
    videoContext_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &targetRect);

    vpInWidth_ = inW;
    vpInHeight_ = inH;
    vpContentW_ = contentW;
    vpContentH_ = contentH;
    return S_OK;
}

bool VideoPipeline::EnsurePipResources() {
    if (pipVs_ && pipPs_ && pipSampler_ && pipBlend_ && pipRast_ && pipConstBuf_) {
        return true;
    }
    if (!d3dDevice_) return false;

    if (FAILED(d3dDevice_->CreateVertexShader(kPipVsBytecode, sizeof(kPipVsBytecode), nullptr, &pipVs_))) {
        return false;
    }
    if (FAILED(d3dDevice_->CreatePixelShader(kPipPsBytecode, sizeof(kPipPsBytecode), nullptr, &pipPs_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(d3dDevice_->CreateSamplerState(&sd, &pipSampler_))) {
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(d3dDevice_->CreateBlendState(&bd, &pipBlend_))) {
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    if (FAILED(d3dDevice_->CreateRasterizerState(&rd, &pipRast_))) {
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3dDevice_->CreateBuffer(&cbd, nullptr, &pipConstBuf_))) {
        return false;
    }

    return true;
}

ID3D11Texture2D* VideoPipeline::CompositeWebcamOverlay(
    ID3D11Texture2D* srcTex,
    const D3D11_TEXTURE2D_DESC& srcDesc,
    uint32_t validW,
    uint32_t validH)
{
    if (!webcam_ || !webcam_->IsEnabled() || !srcTex || validW < 160 || validH < 120) {
        return srcTex;
    }

    // Yeni kamera karesi geldiyse VRAM dokusunu güncelle; gelmediyse bloklamadan son kareyi kullan
    uint32_t newW = 0, newH = 0;
    if (webcam_->CopyLatestFrameIfNewer(lastWebcamSeq_, webcamStagingBuf_, newW, newH) &&
        newW > 0 && newH > 0 && webcamStagingBuf_.size() >= static_cast<size_t>(newW) * newH * 4u)
    {
        if (!webcamTex_ || webcamTexW_ != newW || webcamTexH_ != newH) {
            webcamSrv_.Reset();
            webcamTex_.Reset();

            D3D11_TEXTURE2D_DESC td{};
            td.Width = newW;
            td.Height = newH;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DYNAMIC;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (SUCCEEDED(d3dDevice_->CreateTexture2D(&td, nullptr, &webcamTex_)) &&
                SUCCEEDED(d3dDevice_->CreateShaderResourceView(webcamTex_.Get(), nullptr, &webcamSrv_)))
            {
                webcamTexW_ = newW;
                webcamTexH_ = newH;
            } else {
                webcamTex_.Reset();
                webcamSrv_.Reset();
                webcamTexW_ = 0;
                webcamTexH_ = 0;
            }
        }

        if (webcamTex_) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(d3dContext_->Map(webcamTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                const size_t rowBytes = static_cast<size_t>(newW) * 4u;
                BYTE* dst = static_cast<BYTE*>(mapped.pData);
                for (uint32_t y = 0; y < newH; ++y) {
                    std::memcpy(dst + static_cast<size_t>(y) * mapped.RowPitch,
                                webcamStagingBuf_.data() + static_cast<size_t>(y) * rowBytes,
                                rowBytes);
                }
                d3dContext_->Unmap(webcamTex_.Get(), 0);
                hasUploadedWebcamFrame_ = true;
            }
        }
    }

    if (!hasUploadedWebcamFrame_ || !webcamSrv_ || webcamTexW_ == 0 || webcamTexH_ == 0) {
        return srcTex;
    }
    if (!EnsurePipResources()) {
        return srcTex;
    }

    // Ekran karesi boyutuna uygun ara BGRA RTV dokusu
    bool needCompAlloc = !compositedBgraTex_ || !compositedRtv_;
    if (!needCompAlloc) {
        D3D11_TEXTURE2D_DESC cd{};
        compositedBgraTex_->GetDesc(&cd);
        needCompAlloc = (cd.Width != srcDesc.Width || cd.Height != srcDesc.Height);
    }
    if (needCompAlloc) {
        compositedRtv_.Reset();
        compositedBgraTex_.Reset();

        D3D11_TEXTURE2D_DESC cd{};
        cd.Width = srcDesc.Width;
        cd.Height = srcDesc.Height;
        cd.MipLevels = 1;
        cd.ArraySize = 1;
        cd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        cd.SampleDesc.Count = 1;
        cd.Usage = D3D11_USAGE_DEFAULT;
        cd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3dDevice_->CreateTexture2D(&cd, nullptr, &compositedBgraTex_)) ||
            FAILED(d3dDevice_->CreateRenderTargetView(compositedBgraTex_.Get(), nullptr, &compositedRtv_)))
        {
            compositedRtv_.Reset();
            compositedBgraTex_.Reset();
            return srcTex;
        }
    }

    // VRAM içi kopya + seçili köşeye yuvarlatılmış PiP çizimi
    d3dContext_->CopyResource(compositedBgraTex_.Get(), srcTex);

    float widthRatio = 0.20f;
    if (webcamSize_ == WebcamSize::Small) widthRatio = 0.15f;
    else if (webcamSize_ == WebcamSize::Large) widthRatio = 0.25f;

    const uint32_t pipW = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::lround(static_cast<double>(validW) * widthRatio)),
        96u, std::max(96u, validW / 2u));
    const double camAspect = static_cast<double>(webcamTexH_) / static_cast<double>(webcamTexW_);
    const uint32_t pipH = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::lround(static_cast<double>(pipW) * camAspect)),
        72u, std::max(72u, validH / 2u));

    const uint32_t margin = std::clamp<uint32_t>(validW / 64u, 14u, 36u);
    uint32_t pipX = margin;
    uint32_t pipY = margin;
    switch (webcamPos_) {
    case WebcamPosition::BottomRight:
        pipX = (validW > pipW + margin) ? (validW - pipW - margin) : 0u;
        pipY = (validH > pipH + margin) ? (validH - pipH - margin) : 0u;
        break;
    case WebcamPosition::BottomLeft:
        pipX = margin;
        pipY = (validH > pipH + margin) ? (validH - pipH - margin) : 0u;
        break;
    case WebcamPosition::TopRight:
        pipX = (validW > pipW + margin) ? (validW - pipW - margin) : 0u;
        pipY = margin;
        break;
    case WebcamPosition::TopLeft:
        pipX = margin;
        pipY = margin;
        break;
    }

    struct PipCbData {
        float sizeX;
        float sizeY;
        float cornerRadius;
        float borderWidth;
    };
    D3D11_MAPPED_SUBRESOURCE cbMap{};
    if (SUCCEEDED(d3dContext_->Map(pipConstBuf_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap))) {
        auto* cb = static_cast<PipCbData*>(cbMap.pData);
        cb->sizeX = static_cast<float>(pipW);
        cb->sizeY = static_cast<float>(pipH);
        cb->cornerRadius = std::clamp(static_cast<float>(pipW) * 0.045f, 8.0f, 18.0f);
        cb->borderWidth = 2.4f;
        d3dContext_->Unmap(pipConstBuf_.Get(), 0);
    }

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(pipX);
    vp.TopLeftY = static_cast<float>(pipY);
    vp.Width = static_cast<float>(pipW);
    vp.Height = static_cast<float>(pipH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = compositedRtv_.Get();
    ID3D11ShaderResourceView* srv = webcamSrv_.Get();
    ID3D11SamplerState* samp = pipSampler_.Get();
    ID3D11Buffer* cbuf = pipConstBuf_.Get();
    const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    d3dContext_->OMSetRenderTargets(1, &rtv, nullptr);
    d3dContext_->OMSetBlendState(pipBlend_.Get(), blendFactor, 0xFFFFFFFFu);
    d3dContext_->RSSetState(pipRast_.Get());
    d3dContext_->RSSetViewports(1, &vp);
    d3dContext_->IASetInputLayout(nullptr);
    d3dContext_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d3dContext_->VSSetShader(pipVs_.Get(), nullptr, 0);
    d3dContext_->PSSetShader(pipPs_.Get(), nullptr, 0);
    d3dContext_->PSSetConstantBuffers(0, 1, &cbuf);
    d3dContext_->PSSetShaderResources(0, 1, &srv);
    d3dContext_->PSSetSamplers(0, 1, &samp);
    d3dContext_->Draw(3, 0);

    ID3D11RenderTargetView* nullRtv = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    d3dContext_->OMSetRenderTargets(1, &nullRtv, nullptr);
    d3dContext_->PSSetShaderResources(0, 1, &nullSrv);
    return compositedBgraTex_.Get();
}

void VideoPipeline::OnFrameArrived(
    const wgc::Direct3D11CaptureFramePool& sender,
    const winrt::Windows::Foundation::IInspectable&)
{
    // Durdurma istendiyse kilit bile almadan hemen dön
    if (!active_.load(std::memory_order_acquire)) {
        return;
    }

    std::unique_lock<std::mutex> lock(callbackMutex_, std::try_to_lock);
    if (!lock.owns_lock() || !active_.load(std::memory_order_acquire)) {
        return;
    }

    auto frame = sender.TryGetNextFrame();
    if (!frame) {
        return;
    }

    // Erken dönüşler dahil her koşulda WGC karesini kesin olarak serbest bırak
    struct FrameCloseGuard {
        wgc::Direct3D11CaptureFrame& f;
        bool closed = false;
        ~FrameCloseGuard() { CloseNow(); }
        void CloseNow() noexcept {
            if (!closed && f) {
                try { f.Close(); } catch (...) {}
                closed = true;
            }
        }
    } frameGuard{ frame };

    const int64_t captureTimeHns = clock_->NowHns();
    const auto contentSize = frame.ContentSize();

    // Pencere yeniden boyutlandırıldıysa havuzu güvenle yenile
    if (contentSize.Width > 0 && contentSize.Height > 0 &&
        (contentSize.Width != lastPoolSize_.Width || contentSize.Height != lastPoolSize_.Height))
    {
        lastPoolSize_ = contentSize;
        try {
            sender.Recreate(
                winrtDevice_,
                wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                3,
                lastPoolSize_);
        } catch (const winrt::hresult_error&) {
            return;
        }
    }

    auto surface = frame.Surface();
    auto access = surface.try_as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    if (!access) {
        return;
    }

    ComPtr<ID3D11Texture2D> srcTex;
    if (FAILED(access->GetInterface(IID_PPV_ARGS(&srcTex))) || !srcTex) {
        return;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);

    const uint32_t validW = std::clamp<uint32_t>(
        contentSize.Width > 0 ? static_cast<uint32_t>(contentSize.Width) : srcDesc.Width,
        1u, srcDesc.Width);
    const uint32_t validH = std::clamp<uint32_t>(
        contentSize.Height > 0 ? static_cast<uint32_t>(contentSize.Height) : srcDesc.Height,
        1u, srcDesc.Height);

    if (FAILED(EnsureVideoProcessor(srcDesc.Width, srcDesc.Height, validW, validH))) {
        return;
    }

    // Webcam açıksa ekran karesi üzerine GPU'da yuvarlatılmış PiP katmanı bindir
    ID3D11Texture2D* blitInputTex = CompositeWebcamOverlay(srcTex.Get(), srcDesc, validW, validH);

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.FourCC = 0;
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivDesc.Texture2D.MipSlice = 0;
    ivDesc.Texture2D.ArraySlice = 0;

    ComPtr<ID3D11VideoProcessorInputView> inputView;
    HRESULT hr = videoDevice_->CreateVideoProcessorInputView(
        blitInputTex, vpEnum_.Get(), &ivDesc, &inputView);

    // Bazı sürücülerde WGC paylaşım bayrakları doğrudan VPIV desteklemezse VRAM içi kopya kullan
    if (FAILED(hr)) {
        bool needAlloc = !fallbackBgraTex_;
        if (!needAlloc) {
            D3D11_TEXTURE2D_DESC fbDesc{};
            fallbackBgraTex_->GetDesc(&fbDesc);
            needAlloc = (fbDesc.Width != srcDesc.Width || fbDesc.Height != srcDesc.Height);
        }
        if (needAlloc) {
            fallbackBgraTex_.Reset();
            D3D11_TEXTURE2D_DESC fbDesc{};
            fbDesc.Width = srcDesc.Width;
            fbDesc.Height = srcDesc.Height;
            fbDesc.MipLevels = 1;
            fbDesc.ArraySize = 1;
            fbDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            fbDesc.SampleDesc.Count = 1;
            fbDesc.Usage = D3D11_USAGE_DEFAULT;
            fbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(d3dDevice_->CreateTexture2D(&fbDesc, nullptr, &fallbackBgraTex_))) {
                return;
            }
        }
        d3dContext_->CopyResource(fallbackBgraTex_.Get(), blitInputTex);
        hr = videoDevice_->CreateVideoProcessorInputView(
            fallbackBgraTex_.Get(), vpEnum_.Get(), &ivDesc, &inputView);
        if (FAILED(hr)) {
            return;
        }
    }

    OutputSlot& slot = nv12Pool_[poolIndex_];
    poolIndex_ = (poolIndex_ + 1) % kPoolSize;

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView.Get();

    hr = videoContext_->VideoProcessorBlt(vp_.Get(), slot.outputView.Get(), 0, 1, &stream);
    // WGC dokusuna bağlı D3D11 görünümlerini frame.Close() öncesinde serbest bırak
    inputView.Reset();
    srcTex.Reset();
    access = nullptr;
    surface = nullptr;

    if (SUCCEEDED(hr)) {
        d3dContext_->Flush();
    } else {
        return;
    }

    // WGC karesini hemen havuza iade et
    frameGuard.CloseNow();

    // NV12 dokusu ve callback kopyasını alıp callbackMutex_'i WriteSample öncesinde bırak (kilit terslenmesi önlenir)
    ComPtr<ID3D11Texture2D> outTex = slot.texture;
    FrameCallback cb = onFrame_;
    lock.unlock();

    if (active_.load(std::memory_order_acquire) && cb && outTex) {
        cb(outTex.Get(), captureTimeHns);
    }
}

} // namespace kaptiv
