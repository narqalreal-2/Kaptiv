#include "webcam_pipeline.hpp"

#include <mferror.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace kaptiv {

namespace {

inline uint8_t ClampByte(int v) noexcept {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Yedek yol: yalnızca sürücü RGB32 kabul etmeyip NV12 döndürürse kullanılır
void ConvertNv12ToBgra(
    const uint8_t* nv12,
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    uint8_t* outBgra)
{
    const uint8_t* yPlane = nv12;
    const uint8_t* uvPlane = nv12 + static_cast<size_t>(stride) * height;

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* yRow = yPlane + static_cast<size_t>(y) * stride;
        const uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2u) * stride;
        uint8_t* dst = outBgra + static_cast<size_t>(y) * width * 4u;

        for (uint32_t x = 0; x < width; ++x) {
            const int Y = static_cast<int>(yRow[x]) - 16;
            const uint32_t uvIdx = (x & ~1u);
            const int U = static_cast<int>(uvRow[uvIdx]) - 128;
            const int V = static_cast<int>(uvRow[uvIdx + 1u]) - 128;

            const int c = 298 * Y;
            const int r = (c + 409 * V + 128) >> 8;
            const int g = (c - 100 * U - 208 * V + 128) >> 8;
            const int b = (c + 516 * U + 128) >> 8;

            dst[x * 4u + 0u] = ClampByte(b);
            dst[x * 4u + 1u] = ClampByte(g);
            dst[x * 4u + 2u] = ClampByte(r);
            dst[x * 4u + 3u] = 255u;
        }
    }
}

// 1280x720 veya 640x480 @ 30 FPS'e en yakın doğal kamera modunu puanla
int ScoreNativeFormat(uint32_t w, uint32_t h, double fps) {
    if (w < 320 || h < 240 || w > 1920 || h > 1080) {
        return -10000;
    }
    int score = 0;
    if (w == 1280 && h == 720) score += 2000;
    else if (w == 640 && h == 480) score += 1700;
    else if (w == 960 && h == 540) score += 1600;
    else if (w == 800 && h == 600) score += 1500;
    else {
        score += 1000 - std::abs(static_cast<int>(w) - 1280) / 4;
    }

    if (fps >= 28.0 && fps <= 32.0) score += 500;
    else if (fps >= 24.0 && fps <= 60.0) score += 250;
    else if (fps < 15.0) score -= 800;

    return score;
}

} // namespace

std::vector<WebcamDeviceInfo> EnumerateWebcamDevices() {
    std::vector<WebcamDeviceInfo> list;
    const bool mfLocal = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1))) {
        if (SUCCEEDED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
            IMFActivate** devices = nullptr;
            UINT32 count = 0;
            if (SUCCEEDED(MFEnumDeviceSources(attrs.Get(), &devices, &count)) && devices) {
                for (UINT32 i = 0; i < count; ++i) {
                    if (!devices[i]) continue;
                    LPWSTR friendly = nullptr;
                    LPWSTR symLink = nullptr;
                    UINT32 len = 0;

                    WebcamDeviceInfo info{};
                    if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &friendly, &len)) && friendly) {
                        info.name = friendly;
                        CoTaskMemFree(friendly);
                    }
                    if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &symLink, &len)) && symLink) {
                        info.id = symLink;
                        CoTaskMemFree(symLink);
                    }
                    if (!info.id.empty()) {
                        if (info.name.empty()) {
                            info.name = L"Kamera " + std::to_wstring(list.size() + 1);
                        }
                        list.push_back(std::move(info));
                    }
                    devices[i]->Release();
                }
                CoTaskMemFree(devices);
            }
        }
    }

    if (mfLocal) {
        MFShutdown();
    }
    return list;
}

WebcamPipeline::~WebcamPipeline() {
    Stop();
}

HRESULT WebcamPipeline::Initialize(const std::wstring& deviceId, std::wstring& outError) {
    Stop();

    // Kamera kapalıysa cihaza hiç dokunma (sıfır bellek, kamera ışığı yanmaz)
    if (deviceId.empty() || deviceId == kWebcamDisabledId) {
        return S_OK;
    }

    ComPtr<IMFAttributes> enumAttrs;
    HRESULT hr = MFCreateAttributes(&enumAttrs, 1);
    if (FAILED(hr)) {
        outError = FormatHrError(L"Kamera özellikleri oluşturulamadı", hr);
        return hr;
    }
    hr = enumAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) return hr;

    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    hr = MFEnumDeviceSources(enumAttrs.Get(), &devices, &count);
    if (FAILED(hr) || !devices || count == 0) {
        outError = L"Bağlı kamera bulunamadı.";
        return FAILED(hr) ? hr : MF_E_NOT_FOUND;
    }

    ComPtr<IMFActivate> matched;
    for (UINT32 i = 0; i < count; ++i) {
        if (!devices[i]) continue;
        LPWSTR symLink = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &symLink, &len)) && symLink) {
            if (deviceId == symLink) {
                matched = devices[i];
            }
            CoTaskMemFree(symLink);
        }
        devices[i]->Release();
    }
    CoTaskMemFree(devices);

    if (!matched) {
        outError = L"Seçili kamera artık bağlı değil.";
        return MF_E_NOT_FOUND;
    }

    hr = matched->ActivateObject(IID_PPV_ARGS(&mediaSource_));
    if (FAILED(hr) || !mediaSource_) {
        outError = FormatHrError(L"Kamera açılamadı (başka uygulama kullanıyor olabilir)", hr);
        return FAILED(hr) ? hr : E_FAIL;
    }

    ComPtr<IMFAttributes> readerAttrs;
    hr = MFCreateAttributes(&readerAttrs, 2);
    if (FAILED(hr)) {
        Stop();
        return hr;
    }
    // MJPG / YUY2 / NV12 vb. kamera akışlarını donanım/MF işlemcisiyle doğrudan RGB32'ye çevir
    readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    readerAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);

    hr = MFCreateSourceReaderFromMediaSource(mediaSource_.Get(), readerAttrs.Get(), &reader_);
    if (FAILED(hr) || !reader_) {
        outError = FormatHrError(L"Kamera okuyucusu (IMFSourceReader) oluşturulamadı", hr);
        Stop();
        return FAILED(hr) ? hr : E_FAIL;
    }

    // En uygun doğal çözünürlüğü seç (1280x720 veya 640x480 @ 30 FPS)
    uint32_t bestW = 1280;
    uint32_t bestH = 720;
    UINT32 bestFpsNum = 30;
    UINT32 bestFpsDen = 1;
    int bestScore = -20000;
    bool foundNative = false;

    for (DWORD idx = 0; idx < 128; ++idx) {
        ComPtr<IMFMediaType> nativeType;
        if (FAILED(reader_->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), idx, &nativeType))) {
            break;
        }
        UINT32 w = 0, h = 0;
        if (FAILED(MFGetAttributeSize(nativeType.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0) {
            continue;
        }
        UINT32 num = 30, den = 1;
        MFGetAttributeRatio(nativeType.Get(), MF_MT_FRAME_RATE, &num, &den);
        const double fps = (den > 0) ? (static_cast<double>(num) / static_cast<double>(den)) : 30.0;

        const int score = ScoreNativeFormat(w, h, fps);
        if (score > bestScore) {
            bestScore = score;
            bestW = w;
            bestH = h;
            bestFpsNum = (num > 0 && den > 0) ? num : 30;
            bestFpsDen = (num > 0 && den > 0) ? den : 1;
            foundNative = true;
        }
    }

    // 1. Tercih: Doğrudan RGB32 (BGRA) çıkış
    auto tryConfigure = [&](const GUID& subtype, bool useSize) -> HRESULT {
        ComPtr<IMFMediaType> req;
        HRESULT thr = MFCreateMediaType(&req);
        if (FAILED(thr)) return thr;
        req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        req->SetGUID(MF_MT_SUBTYPE, subtype);
        if (useSize && foundNative) {
            MFSetAttributeSize(req.Get(), MF_MT_FRAME_SIZE, bestW, bestH);
            MFSetAttributeRatio(req.Get(), MF_MT_FRAME_RATE, bestFpsNum, bestFpsDen);
        }
        return reader_->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, req.Get());
    };

    hr = tryConfigure(MFVideoFormat_RGB32, true);
    if (FAILED(hr)) {
        hr = tryConfigure(MFVideoFormat_RGB32, false);
    }
    if (SUCCEEDED(hr)) {
        isNv12_ = false;
    } else {
        // 2. Yedek: NV12 çıkış
        hr = tryConfigure(MFVideoFormat_NV12, true);
        if (FAILED(hr)) {
            hr = tryConfigure(MFVideoFormat_NV12, false);
        }
        if (FAILED(hr)) {
            outError = FormatHrError(L"Kamera video formatı (RGB32/NV12) ayarlanamadı", hr);
            Stop();
            return hr;
        }
        isNv12_ = true;
    }

    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

    ReadActiveFormat();
    if (width_ == 0 || height_ == 0) {
        outError = L"Kamera geçerli bir çözünürlük bildirmedi.";
        Stop();
        return E_FAIL;
    }

    initialized_ = true;
    frameSeq_.store(0, std::memory_order_release);
    return S_OK;
}

void WebcamPipeline::ReadActiveFormat() {
    if (!reader_) return;
    ComPtr<IMFMediaType> cur;
    if (FAILED(reader_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &cur)) || !cur) {
        return;
    }

    UINT32 w = 0, h = 0;
    if (SUCCEEDED(MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h))) {
        width_ = w;
        height_ = h;
    }

    GUID subtype{};
    if (SUCCEEDED(cur->GetGUID(MF_MT_SUBTYPE, &subtype))) {
        isNv12_ = (subtype == MFVideoFormat_NV12);
    }

    UINT32 rawStride = 0;
    if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
        stride_ = static_cast<LONG>(rawStride);
    } else {
        LONG calcStride = 0;
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(isNv12_ ? MFVideoFormat_NV12.Data1 : BI_RGB, width_, &calcStride))) {
            stride_ = calcStride;
        } else {
            stride_ = static_cast<LONG>(isNv12_ ? width_ : (width_ * 4u));
        }
    }
}

void WebcamPipeline::Start() {
    if (!initialized_ || !reader_) return;
    if (running_.exchange(true, std::memory_order_acq_rel)) return;
    captureThread_ = std::thread(&WebcamPipeline::CaptureThreadProc, this);
}

void WebcamPipeline::Stop() {
    running_.store(false, std::memory_order_release);

    // Bekleyen ReadSample çağrısını anında uyandırmak için önce kaynağı kapat
    if (mediaSource_) {
        try {
            mediaSource_->Shutdown();
        } catch (...) {}
    }

    if (captureThread_.joinable()) {
        captureThread_.join();
    }

    reader_.Reset();
    mediaSource_.Reset();
    initialized_ = false;
    width_ = 0;
    height_ = 0;
    stride_ = 0;

    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        latestBgra_.clear();
        latestBgra_.shrink_to_fit();
        latestWidth_ = 0;
        latestHeight_ = 0;
    }
    frameSeq_.store(0, std::memory_order_release);
}

bool WebcamPipeline::CopyLatestFrameIfNewer(
    uint64_t& inOutSeq,
    std::vector<uint8_t>& outBgra,
    uint32_t& outWidth,
    uint32_t& outHeight) const
{
    const uint64_t curSeq = frameSeq_.load(std::memory_order_acquire);
    if (curSeq == 0 || curSeq == inOutSeq) {
        return false;
    }

    std::lock_guard<std::mutex> lock(frameMutex_);
    if (latestBgra_.empty() || latestWidth_ == 0 || latestHeight_ == 0) {
        return false;
    }
    outBgra = latestBgra_;
    outWidth = latestWidth_;
    outHeight = latestHeight_;
    inOutSeq = curSeq;
    return true;
}

void WebcamPipeline::CaptureThreadProc() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::vector<uint8_t> workBuf;
    while (running_.load(std::memory_order_acquire)) {
        DWORD streamFlags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;

        HRESULT hr = reader_->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
            0,
            nullptr,
            &streamFlags,
            &timestamp,
            &sample);

        if (!running_.load(std::memory_order_acquire)) {
            break;
        }
        if (FAILED(hr) || (streamFlags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            break;
        }
        if (streamFlags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            ReadActiveFormat();
        }
        if (!sample || width_ == 0 || height_ == 0) {
            continue;
        }

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) {
            continue;
        }

        const uint32_t w = width_;
        const uint32_t h = height_;
        const size_t dstRowBytes = static_cast<size_t>(w) * 4u;
        workBuf.resize(dstRowBytes * h);

        bool converted = false;
        ComPtr<IMF2DBuffer> buf2D;
        if (SUCCEEDED(buf.As(&buf2D)) && buf2D) {
            BYTE* scan0 = nullptr;
            LONG pitch = 0;
            if (SUCCEEDED(buf2D->Lock2D(&scan0, &pitch)) && scan0) {
                if (!isNv12_) {
                    for (uint32_t y = 0; y < h; ++y) {
                        const BYTE* srcRow = scan0 + static_cast<ptrdiff_t>(y) * pitch;
                        std::memcpy(workBuf.data() + static_cast<size_t>(y) * dstRowBytes, srcRow, dstRowBytes);
                    }
                    converted = true;
                } else if (pitch > 0) {
                    ConvertNv12ToBgra(scan0, w, h, static_cast<uint32_t>(pitch), workBuf.data());
                    converted = true;
                }
                buf2D->Unlock2D();
            }
        }

        if (!converted) {
            BYTE* data = nullptr;
            DWORD maxLen = 0, curLen = 0;
            if (SUCCEEDED(buf->Lock(&data, &maxLen, &curLen)) && data) {
                if (!isNv12_) {
                    const LONG s = (stride_ != 0) ? stride_ : static_cast<LONG>(dstRowBytes);
                    const size_t absStride = static_cast<size_t>(s < 0 ? -s : s);
                    if (curLen >= absStride * h) {
                        for (uint32_t y = 0; y < h; ++y) {
                            const uint32_t srcY = (s < 0) ? (h - 1u - y) : y;
                            const BYTE* srcRow = data + static_cast<size_t>(srcY) * absStride;
                            std::memcpy(workBuf.data() + static_cast<size_t>(y) * dstRowBytes, srcRow, dstRowBytes);
                        }
                        converted = true;
                    }
                } else {
                    const uint32_t nvStride = (stride_ > 0) ? static_cast<uint32_t>(stride_) : w;
                    if (curLen >= static_cast<DWORD>(nvStride * h * 3u / 2u)) {
                        ConvertNv12ToBgra(data, w, h, nvStride, workBuf.data());
                        converted = true;
                    }
                }
                buf->Unlock();
            }
        }

        if (converted && running_.load(std::memory_order_acquire)) {
            {
                std::lock_guard<std::mutex> lock(frameMutex_);
                latestBgra_.swap(workBuf);
                latestWidth_ = w;
                latestHeight_ = h;
            }
            frameSeq_.fetch_add(1, std::memory_order_release);
        }
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

} // namespace kaptiv
