#include "audio_pipeline.hpp"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <propsys.h>
#include <avrt.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

using Microsoft::WRL::ComPtr;

namespace kaptiv {

namespace {

constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } },
    14
};

constexpr GUID kSubFormatIeeeFloat = {
    0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};

constexpr GUID kSubFormatPcm = {
    0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};

struct CoTaskMemDeleter {
    void operator()(void* p) const noexcept {
        if (p) CoTaskMemFree(p);
    }
};

// 0.85'e kadar tamamen şeffaf, üzerinde yumuşak tanh doygunluğu (sert dijital kırpılmayı önler)
inline float SoftLimit(float x) noexcept {
    constexpr float kKnee = 0.85f;
    const float ax = std::fabs(x);
    if (ax <= kKnee) return x;
    const float excess = (ax - kKnee) / (1.0f - kKnee);
    const float limited = kKnee + (1.0f - kKnee) * std::tanh(excess);
    return x >= 0.0f ? limited : -limited;
}

// Doğrusal genliği -54 dBFS .. 0 dBFS aralığında algısal VU ölçeğine (0.0 - 1.0) çevirir
inline float AmplitudeToMeter(float amp) noexcept {
    if (amp <= 0.0005f) return 0.0f;
    const float clamped = std::min(amp, 1.0f);
    const float db = 20.0f * std::log10(clamped);
    return std::clamp((db + 54.0f) / 54.0f, 0.0f, 1.0f);
}

inline float ComputeMeterLevel(const float* stereoSamples, size_t sampleCount, float gain) noexcept {
    if (!stereoSamples || sampleCount == 0) return 0.0f;
    float peak = 0.0f;
    double sumSq = 0.0;
    for (size_t i = 0; i < sampleCount; ++i) {
        const float v = std::fabs(SoftLimit(stereoSamples[i] * gain));
        if (v > peak) peak = v;
        sumSq += static_cast<double>(v) * static_cast<double>(v);
    }
    const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(sampleCount)));
    // Konuşma ve müzikte doğal görünüm için RMS + Peak karışımı
    const float blended = std::min(1.0f, peak * 0.65f + rms * 0.35f);
    return AmplitudeToMeter(blended);
}

struct FloatFifo {
    std::vector<float> data;
    size_t readPos = 0;

    size_t AvailableFrames() const noexcept {
        return (data.size() - readPos) / 2;
    }

    void Append(const float* stereo, size_t frames) {
        if (frames == 0) return;
        if (readPos > 0 && readPos == data.size()) {
            data.clear();
            readPos = 0;
        }
        data.insert(data.end(), stereo, stereo + frames * 2);
    }

    void TrimToMaxFrames(size_t maxFrames) {
        const size_t avail = AvailableFrames();
        if (avail > maxFrames) {
            readPos += (avail - maxFrames) * 2;
            CompactIfNeeded();
        }
    }

    void Clear() {
        data.clear();
        readPos = 0;
    }

    void Consume(float* dstStereo, size_t frames) {
        const size_t avail = AvailableFrames();
        const size_t take = std::min(avail, frames);
        if (take > 0) {
            std::memcpy(dstStereo, data.data() + readPos, take * 2 * sizeof(float));
            readPos += take * 2;
        }
        if (take < frames) {
            std::memset(dstStereo + take * 2, 0, (frames - take) * 2 * sizeof(float));
        }
        CompactIfNeeded();
    }

    void CompactIfNeeded() {
        if (readPos >= 9600 * 2) {
            data.erase(data.begin(), data.begin() + static_cast<ptrdiff_t>(readPos));
            readPos = 0;
        }
    }
};

class WasapiStream {
public:
    HRESULT OpenWithRetry(
        IMMDeviceEnumerator* enumerator,
        const std::wstring& deviceId,
        bool loopback,
        const std::atomic<bool>& runningFlag,
        int maxAttempts = 4,
        DWORD retryDelayMs = 175)
    {
        HRESULT lastHr = E_FAIL;
        for (int attempt = 0; attempt < maxAttempts; ++attempt) {
            if (!runningFlag.load(std::memory_order_acquire)) {
                return E_ABORT;
            }
            Close();
            lastHr = Open(enumerator, deviceId, loopback);
            if (SUCCEEDED(lastHr)) {
                return S_OK;
            }
            if (attempt + 1 < maxAttempts) {
                DWORD waited = 0;
                while (waited < retryDelayMs && runningFlag.load(std::memory_order_acquire)) {
                    const DWORD step = std::min<DWORD>(25, retryDelayMs - waited);
                    Sleep(step);
                    waited += step;
                }
            }
        }
        Close();
        return lastHr;
    }

    HRESULT Open(IMMDeviceEnumerator* enumerator, const std::wstring& deviceId, bool loopback) {
        ComPtr<IMMDevice> device;
        HRESULT hr = S_OK;
        if (deviceId.empty()) {
            hr = enumerator->GetDefaultAudioEndpoint(
                loopback ? eRender : eCapture,
                loopback ? eConsole : eCommunications,
                &device);
            if (FAILED(hr) && !loopback) {
                hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
            }
        } else {
            hr = enumerator->GetDevice(deviceId.c_str(), &device);
        }
        if (FAILED(hr)) return hr;

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(audioClient_.GetAddressOf()));
        if (FAILED(hr)) return hr;

        WAVEFORMATEX* rawFmt = nullptr;
        hr = audioClient_->GetMixFormat(&rawFmt);
        if (FAILED(hr) || !rawFmt) return FAILED(hr) ? hr : E_FAIL;
        std::unique_ptr<WAVEFORMATEX, CoTaskMemDeleter> fmtGuard(rawFmt);

        sampleRate_ = rawFmt->nSamplesPerSec;
        channels_ = rawFmt->nChannels;
        bitsPerSample_ = rawFmt->wBitsPerSample;

        if (rawFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            isFloat_ = true;
        } else if (rawFmt->wFormatTag == WAVE_FORMAT_PCM) {
            isFloat_ = false;
        } else if (rawFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && rawFmt->cbSize >= 22) {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(rawFmt);
            isFloat_ = (IsEqualGUID(ext->SubFormat, kSubFormatIeeeFloat) != 0);
            if (!isFloat_ && !IsEqualGUID(ext->SubFormat, kSubFormatPcm)) {
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
            }
        } else {
            return AUDCLNT_E_UNSUPPORTED_FORMAT;
        }

        const DWORD flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        const REFERENCE_TIME bufferDuration = 400'000; // 40 ms
        hr = audioClient_->Initialize(
            AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, rawFmt, nullptr);
        if (FAILED(hr)) return hr;

        hr = audioClient_->GetService(IID_PPV_ARGS(&captureClient_));
        if (FAILED(hr)) return hr;

        hr = audioClient_->Start();
        return hr;
    }

    void Close() {
        if (audioClient_) {
            audioClient_->Stop();
        }
        captureClient_.Reset();
        audioClient_.Reset();
    }

    void DrainInto(FloatFifo& outFifo, bool discardOnly) {
        if (!captureClient_) return;

        UINT32 packetFrames = 0;
        while (SUCCEEDED(captureClient_->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            if (FAILED(captureClient_->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) {
                break;
            }

            if (!discardOnly && numFrames > 0) {
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
                ConvertAndResample(data, numFrames, silent, outFifo);
            }

            captureClient_->ReleaseBuffer(numFrames);
        }
    }

    // Önizleme VU ölçeri için yeniden örnekleme yapmadan doğrudan RMS/Peak ölçer (sıfır ekstra yük)
    float DrainAndMeasureLevel(float gain) {
        if (!captureClient_) return 0.0f;

        float peak = 0.0f;
        double sumSq = 0.0;
        size_t totalSamples = 0;

        UINT32 packetFrames = 0;
        while (SUCCEEDED(captureClient_->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            if (FAILED(captureClient_->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) {
                break;
            }

            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
            if (!silent && numFrames > 0) {
                const uint32_t bytesPerFrame = channels_ * (bitsPerSample_ / 8);
                for (uint32_t i = 0; i < numFrames; ++i) {
                    const BYTE* f = data + static_cast<size_t>(i) * bytesPerFrame;
                    for (uint32_t ch = 0; ch < std::min(channels_, 2u); ++ch) {
                        const float v = std::fabs(SoftLimit(ReadSampleNormalized(f, ch) * gain));
                        if (v > peak) peak = v;
                        sumSq += static_cast<double>(v) * static_cast<double>(v);
                        ++totalSamples;
                    }
                }
            }

            captureClient_->ReleaseBuffer(numFrames);
        }

        if (totalSamples == 0) return 0.0f;
        const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(totalSamples)));
        const float blended = std::min(1.0f, peak * 0.65f + rms * 0.35f);
        return AmplitudeToMeter(blended);
    }

private:
    float ReadSampleNormalized(const BYTE* framePtr, uint32_t ch) const noexcept {
        if (isFloat_ && bitsPerSample_ == 32) {
            return reinterpret_cast<const float*>(framePtr)[ch];
        }
        if (!isFloat_ && bitsPerSample_ == 16) {
            return static_cast<float>(reinterpret_cast<const int16_t*>(framePtr)[ch]) / 32768.0f;
        }
        if (!isFloat_ && bitsPerSample_ == 32) {
            return static_cast<float>(reinterpret_cast<const int32_t*>(framePtr)[ch]) / 2147483648.0f;
        }
        if (!isFloat_ && bitsPerSample_ == 24) {
            const BYTE* p = framePtr + ch * 3;
            int32_t v = (static_cast<int32_t>(p[0])) |
                        (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(static_cast<int8_t>(p[2])) << 16);
            return static_cast<float>(v) / 8388608.0f;
        }
        return 0.0f;
    }

    void ConvertAndResample(const BYTE* data, uint32_t numFrames, bool silent, FloatFifo& outFifo) {
        stereoScratch_.resize(static_cast<size_t>(numFrames) * 2);

        if (silent) {
            std::fill(stereoScratch_.begin(), stereoScratch_.end(), 0.0f);
        } else {
            const uint32_t bytesPerFrame = channels_ * (bitsPerSample_ / 8);
            for (uint32_t i = 0; i < numFrames; ++i) {
                const BYTE* f = data + static_cast<size_t>(i) * bytesPerFrame;
                float l = 0.0f;
                float r = 0.0f;
                if (channels_ == 1) {
                    l = r = ReadSampleNormalized(f, 0);
                } else if (channels_ == 2) {
                    l = ReadSampleNormalized(f, 0);
                    r = ReadSampleNormalized(f, 1);
                } else {
                    l = ReadSampleNormalized(f, 0);
                    r = ReadSampleNormalized(f, 1);
                    if (channels_ >= 3) {
                        const float c = ReadSampleNormalized(f, 2) * 0.7071f;
                        l += c;
                        r += c;
                    }
                    if (channels_ >= 6) {
                        l += ReadSampleNormalized(f, 4) * 0.7071f;
                        r += ReadSampleNormalized(f, 5) * 0.7071f;
                    }
                }
                stereoScratch_[static_cast<size_t>(i) * 2] = l;
                stereoScratch_[static_cast<size_t>(i) * 2 + 1] = r;
            }
        }

        if (sampleRate_ == AudioPipeline::kSampleRate) {
            outFifo.Append(stereoScratch_.data(), numFrames);
            return;
        }

        const double step = static_cast<double>(sampleRate_) / static_cast<double>(AudioPipeline::kSampleRate);
        resampledScratch_.clear();

        while (resamplePos_ < static_cast<double>(numFrames)) {
            const int64_t idx0 = static_cast<int64_t>(std::floor(resamplePos_));
            const float frac = static_cast<float>(resamplePos_ - static_cast<double>(idx0));

            float l0 = prevL_, r0 = prevR_;
            if (idx0 >= 0) {
                l0 = stereoScratch_[static_cast<size_t>(idx0) * 2];
                r0 = stereoScratch_[static_cast<size_t>(idx0) * 2 + 1];
            }

            const size_t idx1 = std::min<size_t>(
                static_cast<size_t>(std::max<int64_t>(0, idx0 + 1)),
                static_cast<size_t>(numFrames - 1));
            const float l1 = stereoScratch_[idx1 * 2];
            const float r1 = stereoScratch_[idx1 * 2 + 1];

            resampledScratch_.push_back(l0 + (l1 - l0) * frac);
            resampledScratch_.push_back(r0 + (r1 - r0) * frac);
            resamplePos_ += step;
        }

        resamplePos_ -= static_cast<double>(numFrames);
        prevL_ = stereoScratch_[static_cast<size_t>(numFrames - 1) * 2];
        prevR_ = stereoScratch_[static_cast<size_t>(numFrames - 1) * 2 + 1];

        if (!resampledScratch_.empty()) {
            outFifo.Append(resampledScratch_.data(), resampledScratch_.size() / 2);
        }
    }

    ComPtr<IAudioClient> audioClient_;
    ComPtr<IAudioCaptureClient> captureClient_;
    uint32_t sampleRate_ = 48000;
    uint32_t channels_ = 2;
    uint32_t bitsPerSample_ = 32;
    bool isFloat_ = true;

    double resamplePos_ = 0.0;
    float prevL_ = 0.0f;
    float prevR_ = 0.0f;
    std::vector<float> stereoScratch_;
    std::vector<float> resampledScratch_;
};

} // namespace

std::vector<AudioDeviceInfo> EnumerateAudioDevices(bool isCapture) {
    std::vector<AudioDeviceInfo> result;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
    {
        return result;
    }

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(
            isCapture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &collection)))
    {
        return result;
    }

    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, &device))) continue;

        LPWSTR rawId = nullptr;
        if (FAILED(device->GetId(&rawId)) || !rawId) continue;
        std::unique_ptr<wchar_t, CoTaskMemDeleter> idGuard(rawId);

        std::wstring friendlyName = rawId;
        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
            PROPVARIANT var{};
            PropVariantInit(&var);
            if (SUCCEEDED(props->GetValue(kPkeyDeviceFriendlyName, &var))) {
                if (var.vt == VT_LPWSTR && var.pwszVal) {
                    friendlyName = var.pwszVal;
                }
                PropVariantClear(&var);
            }
        }

        result.push_back(AudioDeviceInfo{ std::wstring(rawId), std::move(friendlyName) });
    }

    return result;
}

AudioPipeline::~AudioPipeline() {
    Stop();
}

HRESULT AudioPipeline::Initialize(
    const std::wstring& loopbackDeviceId,
    const std::wstring& micDeviceId,
    float loopbackGain,
    float micGain,
    ChunkCallback onChunk,
    ActiveTimeProvider getActiveTimeHns,
    WarningCallback onWarning,
    std::wstring& /*outError*/)
{
    Stop();

    loopbackId_ = loopbackDeviceId;
    micId_ = micDeviceId;
    loopbackGain_.store(loopbackGain, std::memory_order_relaxed);
    micGain_.store(micGain, std::memory_order_relaxed);
    loopbackLevel_.store(0.0f, std::memory_order_relaxed);
    micLevel_.store(0.0f, std::memory_order_relaxed);
    onChunk_ = std::move(onChunk);
    getActiveTimeHns_ = std::move(getActiveTimeHns);
    onWarning_ = std::move(onWarning);

    const bool wantLoopback = (loopbackId_ != kAudioDisabledId);
    const bool wantMic = (micId_ != kAudioDisabledId);
    hasAnyStream_ = wantLoopback || wantMic;
    return S_OK;
}

void AudioPipeline::Start() {
    if (!hasAnyStream_) return;
    paused_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&AudioPipeline::MixerThreadProc, this);
}

void AudioPipeline::Stop() {
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    loopbackLevel_.store(0.0f, std::memory_order_relaxed);
    micLevel_.store(0.0f, std::memory_order_relaxed);
}

void AudioPipeline::MixerThreadProc() {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    DWORD mmcssTaskIdx = 0;
    HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIdx);

    ComPtr<IMMDeviceEnumerator> enumerator;
    std::unique_ptr<WasapiStream> loopbackStream;
    std::unique_ptr<WasapiStream> micStream;
    std::wstring warnings;

    auto appendWarning = [&](const std::wstring& msg) {
        if (!warnings.empty()) warnings += L" | ";
        warnings += msg;
    };

    const HRESULT enumHr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(enumHr)) {
        appendWarning(FormatHrError(L"WASAPI ses yöneticisi başlatılamadı", enumHr));
    } else {
        if (loopbackId_ != kAudioDisabledId) {
            auto s = std::make_unique<WasapiStream>();
            const HRESULT hr = s->OpenWithRetry(enumerator.Get(), loopbackId_, true, running_);
            if (SUCCEEDED(hr)) {
                loopbackStream = std::move(s);
            } else if (hr != E_ABORT) {
                appendWarning(FormatHrError(L"Sistem sesi açılamadı", hr));
            }
        }
        if (micId_ != kAudioDisabledId) {
            auto s = std::make_unique<WasapiStream>();
            const HRESULT hr = s->OpenWithRetry(enumerator.Get(), micId_, false, running_);
            if (SUCCEEDED(hr)) {
                micStream = std::move(s);
            } else if (hr != E_ABORT) {
                appendWarning(FormatHrError(L"Mikrofon açılamadı", hr));
            }
        }
    }

    if (!warnings.empty() && onWarning_) {
        onWarning_(warnings);
    }

    HANDLE timer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    FloatFifo sysFifo;
    FloatFifo micFifo;
    std::vector<float> sysChunk(kChunkFrames * kChannels, 0.0f);
    std::vector<float> micChunk(kChunkFrames * kChannels, 0.0f);
    std::vector<int16_t> outPcm(kChunkFrames * kChannels, 0);

    int64_t emittedFrames = 0;
    constexpr size_t kMaxBufferedFrames = kSampleRate / 10;

    LARGE_INTEGER dueTime{};
    dueTime.QuadPart = -50'000LL;

    while (running_.load(std::memory_order_acquire)) {
        const bool isPaused = paused_.load(std::memory_order_acquire);

        if (loopbackStream) loopbackStream->DrainInto(sysFifo, isPaused);
        if (micStream) micStream->DrainInto(micFifo, isPaused);

        if (isPaused) {
            sysFifo.Clear();
            micFifo.Clear();
            loopbackLevel_.store(0.0f, std::memory_order_relaxed);
            micLevel_.store(0.0f, std::memory_order_relaxed);
        } else {
            sysFifo.TrimToMaxFrames(kMaxBufferedFrames);
            micFifo.TrimToMaxFrames(kMaxBufferedFrames);

            const float sysGain = loopbackGain_.load(std::memory_order_relaxed);
            const float micGain = micGain_.load(std::memory_order_relaxed);

            const int64_t activeHns = getActiveTimeHns_ ? getActiveTimeHns_() : 0;
            const int64_t targetFrames = (activeHns * static_cast<int64_t>(kSampleRate)) / 10'000'000LL;

            while (running_.load(std::memory_order_acquire) &&
                   emittedFrames + static_cast<int64_t>(kChunkFrames) <= targetFrames)
            {
                if (loopbackStream) {
                    sysFifo.Consume(sysChunk.data(), kChunkFrames);
                    loopbackLevel_.store(
                        ComputeMeterLevel(sysChunk.data(), sysChunk.size(), sysGain),
                        std::memory_order_relaxed);
                } else {
                    std::fill(sysChunk.begin(), sysChunk.end(), 0.0f);
                    loopbackLevel_.store(0.0f, std::memory_order_relaxed);
                }

                if (micStream) {
                    micFifo.Consume(micChunk.data(), kChunkFrames);
                    micLevel_.store(
                        ComputeMeterLevel(micChunk.data(), micChunk.size(), micGain),
                        std::memory_order_relaxed);
                } else {
                    std::fill(micChunk.begin(), micChunk.end(), 0.0f);
                    micLevel_.store(0.0f, std::memory_order_relaxed);
                }

                for (size_t i = 0; i < outPcm.size(); ++i) {
                    const float sysS = sysChunk[i] * sysGain;
                    const float micS = micChunk[i] * micGain;
                    const float limited = SoftLimit(sysS + micS);
                    outPcm[i] = static_cast<int16_t>(std::lround(std::clamp(limited, -1.0f, 1.0f) * 32767.0f));
                }

                const int64_t ptsHns = (emittedFrames * 10'000'000LL) / static_cast<int64_t>(kSampleRate);
                if (onChunk_) {
                    onChunk_(outPcm.data(), kChunkFrames, ptsHns, kChunkDurationHns);
                }
                emittedFrames += kChunkFrames;
            }
        }

        if (timer) {
            SetWaitableTimer(timer, &dueTime, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 10);
        } else {
            Sleep(5);
        }
    }

    if (timer) CloseHandle(timer);
    if (loopbackStream) loopbackStream->Close();
    if (micStream) micStream->Close();
    if (mmcssHandle) AvRevertMmThreadCharacteristics(mmcssHandle);
    if (SUCCEEDED(comHr)) CoUninitialize();
}

AudioMonitor::~AudioMonitor() {
    Stop();
}

void AudioMonitor::Start(
    const std::wstring& loopbackDeviceId,
    const std::wstring& micDeviceId,
    float loopbackGain,
    float micGain)
{
    std::lock_guard<std::mutex> lock(lifecycleMutex_);

    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }

    loopbackId_ = loopbackDeviceId;
    micId_ = micDeviceId;
    loopbackGain_.store(loopbackGain, std::memory_order_relaxed);
    micGain_.store(micGain, std::memory_order_relaxed);
    loopbackLevel_.store(0.0f, std::memory_order_relaxed);
    micLevel_.store(0.0f, std::memory_order_relaxed);

    if (loopbackId_ == kAudioDisabledId && micId_ == kAudioDisabledId) {
        return;
    }

    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&AudioMonitor::MonitorThreadProc, this);
}

void AudioMonitor::Stop() {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    loopbackLevel_.store(0.0f, std::memory_order_relaxed);
    micLevel_.store(0.0f, std::memory_order_relaxed);
}

void AudioMonitor::MonitorThreadProc() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    std::unique_ptr<WasapiStream> loopbackStream;
    std::unique_ptr<WasapiStream> micStream;

    if (SUCCEEDED(CoCreateInstance(
            __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
    {
        if (loopbackId_ != kAudioDisabledId) {
            auto s = std::make_unique<WasapiStream>();
            if (SUCCEEDED(s->OpenWithRetry(enumerator.Get(), loopbackId_, true, running_, 3, 150))) {
                loopbackStream = std::move(s);
            }
        }
        if (micId_ != kAudioDisabledId) {
            auto s = std::make_unique<WasapiStream>();
            if (SUCCEEDED(s->OpenWithRetry(enumerator.Get(), micId_, false, running_, 3, 150))) {
                micStream = std::move(s);
            }
        }
    }

    while (running_.load(std::memory_order_acquire)) {
        const float sysGain = loopbackGain_.load(std::memory_order_relaxed);
        const float micGain = micGain_.load(std::memory_order_relaxed);

        if (loopbackStream) {
            loopbackLevel_.store(loopbackStream->DrainAndMeasureLevel(sysGain), std::memory_order_relaxed);
        } else {
            loopbackLevel_.store(0.0f, std::memory_order_relaxed);
        }

        if (micStream) {
            micLevel_.store(micStream->DrainAndMeasureLevel(micGain), std::memory_order_relaxed);
        } else {
            micLevel_.store(0.0f, std::memory_order_relaxed);
        }

        Sleep(30);
    }

    if (loopbackStream) loopbackStream->Close();
    if (micStream) micStream->Close();
    if (SUCCEEDED(comHr)) CoUninitialize();
}

} // namespace kaptiv
