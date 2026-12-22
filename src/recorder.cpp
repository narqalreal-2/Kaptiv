#include "recorder.hpp"

#include <codecapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <memory>

using Microsoft::WRL::ComPtr;

namespace winshot {

namespace {

std::wstring BuildOutputFilePath(const std::wstring& folder) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::wstring dir = folder;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    if (!dir.empty()) {
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    }

    wchar_t fileName[128]{};
    swprintf_s(fileName, L"WinShot_%04u-%02u-%02u_%02u-%02u-%02u.mp4",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    return dir.empty() ? std::wstring(fileName) : (dir + L"\\" + fileName);
}

} // namespace

Recorder::Recorder() {
    mfStarted_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    encoderName_ = DetectHardwareEncoderName();
}

Recorder::~Recorder() {
    Stop();
    if (mfStarted_) {
        MFShutdown();
    }
}

std::wstring Recorder::DetectHardwareEncoderName() {
    MFT_REGISTER_TYPE_INFO outType{ MFMediaType_Video, MFVideoFormat_H264 };
    IMFActivate** activates = nullptr;
    UINT32 count = 0;

    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        nullptr,
        &outType,
        &activates,
        &count);

    std::wstring name = L"Microsoft H.264 (Yazılım)";
    if (SUCCEEDED(hr) && count > 0) {
        LPWSTR friendly = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(activates[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &len)) && friendly) {
            name = friendly;
            CoTaskMemFree(friendly);
        } else {
            name = L"Donanım H.264 (NVENC/QSV/AMF)";
        }
        for (UINT32 i = 0; i < count; ++i) {
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
    }
    return name;
}

HRESULT Recorder::Start(
    const RecordingConfig& config,
    TargetClosedCallback onTargetClosed,
    AudioWarningCallback onAudioWarning,
    std::wstring& outError)
{
    Stop();

    if (!mfStarted_) {
        outError = L"Media Foundation başlatılamadı.";
        return E_FAIL;
    }

    fps_ = std::max(1u, config.fps);
    bitrateKbps_ = config.bitrateKbps;
    frameDurationHns_ = 10'000'000LL / static_cast<int64_t>(fps_);
    encodedVideoFrames_.store(0, std::memory_order_relaxed);
    droppedVideoFrames_.store(0, std::memory_order_relaxed);
    lastStopTimedOut_.store(false, std::memory_order_release);
    hasLastVideoPts_ = false;
    lastVideoPtsHns_ = 0;
    videoStreamIndex_ = 0;
    audioStreamIndex_ = 0;
    hasAudioStream_ = false;
    {
        std::lock_guard<std::mutex> lock(writerMutex_);
        sinkWriter_.Reset();
        dxgiManager_.Reset();
    }
    {
        std::lock_guard<std::mutex> lock(warningMutex_);
        audioWarning_.clear();
    }

    HRESULT hr = video_.Initialize(
        config.source,
        config.targetWidth,
        config.targetHeight,
        fps_,
        clock_,
        [this](ID3D11Texture2D* tex, int64_t ts) { OnVideoFrame(tex, ts); },
        std::move(onTargetClosed),
        outError);
    if (FAILED(hr)) {
        return hr;
    }

    hr = audio_.Initialize(
        config.loopbackDeviceId,
        config.micDeviceId,
        config.loopbackGain,
        config.micGain,
        [this](const int16_t* pcm, uint32_t frames, int64_t pts, int64_t dur) {
            OnAudioChunk(pcm, frames, pts, dur);
        },
        [this]() { return GetActiveTimeHns(); },
        [this, warnCb = std::move(onAudioWarning)](const std::wstring& warning) {
            {
                std::lock_guard<std::mutex> lock(warningMutex_);
                audioWarning_ = warning;
            }
            if (warnCb) {
                warnCb(warning);
            }
        },
        outError);
    if (FAILED(hr)) {
        video_.Stop();
        return hr;
    }

    hasAudioStream_ = audio_.HasAudio();
    outputFilePath_ = BuildOutputFilePath(config.outputFolder);

    hr = InitializeSinkWriter(
        config,
        outputFilePath_,
        video_.OutputWidth(),
        video_.OutputHeight(),
        outError);
    if (FAILED(hr)) {
        video_.Stop();
        audio_.Stop();
        return hr;
    }

    {
        std::lock_guard<std::mutex> lock(timeMutex_);
        startTimeHns_ = clock_.NowHns();
        pauseStartHns_ = 0;
        accumulatedPauseHns_ = 0;
    }

    paused_.store(false, std::memory_order_release);
    recording_.store(true, std::memory_order_release);

    video_.Start();
    audio_.Start();
    return S_OK;
}

HRESULT Recorder::InitializeSinkWriter(
    const RecordingConfig& config,
    const std::wstring& outputPath,
    uint32_t outW,
    uint32_t outH,
    std::wstring& outError)
{
    {
        std::lock_guard<std::mutex> lock(writerMutex_);
        sinkWriter_.Reset();
        dxgiManager_.Reset();
    }

    UINT resetToken = 0;
    HRESULT hr = MFCreateDXGIDeviceManager(&resetToken, &dxgiManager_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"IMFDXGIDeviceManager oluşturulamadı", hr);
        return hr;
    }

    hr = dxgiManager_->ResetDevice(video_.GetD3DDevice(), resetToken);
    if (FAILED(hr)) {
        outError = FormatHrError(L"D3D11 cihazı DXGI yöneticisine bağlanamadı", hr);
        return hr;
    }

    ComPtr<IMFAttributes> attrs;
    hr = MFCreateAttributes(&attrs, 6);
    if (FAILED(hr)) return hr;

    // Zero-copy GPU hattı + Donanım H.264 MFT + Çökme güvenli Fragmented MP4
    attrs->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, dxgiManager_.Get());
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);

    hr = MFCreateSinkWriterFromURL(outputPath.c_str(), nullptr, attrs.Get(), &sinkWriter_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"Fragmented MP4 SinkWriter oluşturulamadı", hr);
        return hr;
    }

    // 1. Video Çıkış Akışı: H.264 High Profile
    ComPtr<IMFMediaType> videoOut;
    hr = MFCreateMediaType(&videoOut);
    if (FAILED(hr)) return hr;

    videoOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    videoOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    videoOut->SetUINT32(MF_MT_AVG_BITRATE, config.bitrateKbps * 1000u);
    videoOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(videoOut.Get(), MF_MT_FRAME_SIZE, outW, outH);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_FRAME_RATE, fps_, 1);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    videoOut->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    // Her 2 saniyede keyframe + fMP4 fragment sınırı (elektrik kesintisinde maks 2 sn kayıp)
    videoOut->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, fps_ * 2u);

    hr = sinkWriter_->AddStream(videoOut.Get(), &videoStreamIndex_);
    if (FAILED(hr)) {
        outError = FormatHrError(L"H.264 video akışı eklenemedi", hr);
        return hr;
    }

    // 2. Video Giriş Akışı: Doğrudan GPU NV12 (BT.709)
    ComPtr<IMFMediaType> videoIn;
    hr = MFCreateMediaType(&videoIn);
    if (FAILED(hr)) return hr;

    videoIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    videoIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    videoIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(videoIn.Get(), MF_MT_FRAME_SIZE, outW, outH);
    MFSetAttributeRatio(videoIn.Get(), MF_MT_FRAME_RATE, fps_, 1);
    MFSetAttributeRatio(videoIn.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    videoIn->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    videoIn->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);

    hr = sinkWriter_->SetInputMediaType(videoStreamIndex_, videoIn.Get(), nullptr);
    if (FAILED(hr)) {
        outError = FormatHrError(L"NV12 video girişi H.264 kodlayıcıya bağlanamadı", hr);
        return hr;
    }

    // 3. Ses Akışı: 48 kHz Stereo PCM -> AAC 192 kbps
    if (hasAudioStream_) {
        ComPtr<IMFMediaType> audioOut;
        hr = MFCreateMediaType(&audioOut);
        if (FAILED(hr)) return hr;

        audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, AudioPipeline::kSampleRate);
        audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, AudioPipeline::kChannels);
        audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); // 192 kbps
        audioOut->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        audioOut->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

        hr = sinkWriter_->AddStream(audioOut.Get(), &audioStreamIndex_);
        if (FAILED(hr)) {
            outError = FormatHrError(L"AAC ses akışı eklenemedi", hr);
            return hr;
        }

        ComPtr<IMFMediaType> audioIn;
        hr = MFCreateMediaType(&audioIn);
        if (FAILED(hr)) return hr;

        constexpr uint32_t blockAlign = AudioPipeline::kChannels * sizeof(int16_t);
        audioIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        audioIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        audioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        audioIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, AudioPipeline::kSampleRate);
        audioIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, AudioPipeline::kChannels);
        audioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, blockAlign);
        audioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, AudioPipeline::kSampleRate * blockAlign);

        hr = sinkWriter_->SetInputMediaType(audioStreamIndex_, audioIn.Get(), nullptr);
        if (FAILED(hr)) {
            outError = FormatHrError(L"PCM ses girişi AAC kodlayıcıya bağlanamadı", hr);
            return hr;
        }
    }

    hr = sinkWriter_->BeginWriting();
    if (FAILED(hr)) {
        outError = FormatHrError(L"SinkWriter::BeginWriting başarısız", hr);
        return hr;
    }

    return S_OK;
}

void Recorder::TogglePause() {
    if (!recording_.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(timeMutex_);
    const int64_t now = clock_.NowHns();
    if (!paused_.load(std::memory_order_relaxed)) {
        pauseStartHns_ = now;
        paused_.store(true, std::memory_order_release);
        audio_.SetPaused(true);
    } else {
        accumulatedPauseHns_ += (now - pauseStartHns_);
        pauseStartHns_ = 0;
        paused_.store(false, std::memory_order_release);
        audio_.SetPaused(false);
    }
}

void Recorder::StopInternal(bool finalizeSink) {
    // Önce üreticileri tamamen durdur ki SinkWriter::Flush/Finalize sırasında yazma olmasın
    video_.Stop();
    audio_.Stop();

    // Sahipliği yerel değişkenlere taşı; sonraki Start() sıfırdan temiz nesneler üretir
    ComPtr<IMFSinkWriter> localWriter;
    ComPtr<IMFDXGIDeviceManager> localDxgi;
    {
        std::lock_guard<std::mutex> lock(writerMutex_);
        localWriter = std::move(sinkWriter_);
        localDxgi = std::move(dxgiManager_);
    }

    if (!localWriter) {
        localDxgi.Reset();
        return;
    }

    if (!finalizeSink) {
        localWriter.Reset();
        localDxgi.Reset();
        return;
    }

    // Flush + Finalize çağrılarını 3 saniyelik zaman aşımı sigortası ile koru
    struct FinalizeContext {
        ComPtr<IMFSinkWriter> writer;
        ComPtr<IMFDXGIDeviceManager> dxgi;
        HANDLE doneEvent = nullptr;

        ~FinalizeContext() {
            writer.Reset();
            dxgi.Reset();
            if (doneEvent) {
                CloseHandle(doneEvent);
                doneEvent = nullptr;
            }
        }
    };

    auto ctx = std::make_shared<FinalizeContext>();
    ctx->writer = std::move(localWriter);
    ctx->dxgi = std::move(localDxgi);
    ctx->doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    if (!ctx->doneEvent) {
        ctx->writer->Flush(static_cast<DWORD>(MF_SINK_WRITER_ALL_STREAMS));
        ctx->writer->Finalize();
        return;
    }

    std::thread finalizeThread([ctx]() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            if (ctx->writer) {
                ctx->writer->Flush(static_cast<DWORD>(MF_SINK_WRITER_ALL_STREAMS));
                ctx->writer->Finalize();
                ctx->writer.Reset();
            }
            ctx->dxgi.Reset();
        } catch (...) {
        }
        SetEvent(ctx->doneEvent);
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
    });

    constexpr DWORD kFinalizeTimeoutMs = 3000;
    const DWORD waitResult = WaitForSingleObject(ctx->doneEvent, kFinalizeTimeoutMs);
    if (waitResult == WAIT_OBJECT_0) {
        lastStopTimedOut_.store(false, std::memory_order_release);
        if (finalizeThread.joinable()) {
            finalizeThread.join();
        }
    } else {
        // Sürücü/MFT takılırsa arayüzü kilitleme; shared_ptr nesne yaşamını güvenle korur
        lastStopTimedOut_.store(true, std::memory_order_release);
        if (finalizeThread.joinable()) {
            finalizeThread.detach();
        }
    }
}

void Recorder::Stop() {
    {
        std::lock_guard<std::mutex> lock(stopThreadMutex_);
        if (stopThread_.joinable()) {
            stopThread_.join();
        }
    }

    const bool wasRecording = recording_.exchange(false, std::memory_order_acq_rel);
    paused_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);
    StopInternal(wasRecording);
}

void Recorder::StopAsync(std::function<void()> onCompleted) {
    if (!recording_.exchange(false, std::memory_order_acq_rel)) {
        stopping_.store(false, std::memory_order_release);
        if (onCompleted) {
            onCompleted();
        }
        return;
    }

    paused_.store(false, std::memory_order_release);
    stopping_.store(true, std::memory_order_release);

    std::lock_guard<std::mutex> lock(stopThreadMutex_);
    if (stopThread_.joinable()) {
        stopThread_.join();
    }

    stopThread_ = std::thread([this, cb = std::move(onCompleted)]() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        // Hata veya istisna olsa bile UI bildirimini kesin olarak tetikle
        struct FinishGuard {
            std::atomic<bool>& stoppingFlag;
            const std::function<void()>& callback;
            HRESULT comResult;
            ~FinishGuard() {
                stoppingFlag.store(false, std::memory_order_release);
                if (SUCCEEDED(comResult)) {
                    CoUninitialize();
                }
                if (callback) {
                    callback();
                }
            }
        } guard{ stopping_, cb, comHr };

        try {
            StopInternal(true);
        } catch (...) {
        }
    });
}

int64_t Recorder::GetActiveTimeHns() const {
    return ActiveTimeAtHns(clock_.NowHns());
}

int64_t Recorder::ActiveTimeAtHns(int64_t rawNowHns) const {
    std::lock_guard<std::mutex> lock(timeMutex_);
    const int64_t refTime = paused_.load(std::memory_order_relaxed) ? pauseStartHns_ : rawNowHns;
    const int64_t active = refTime - startTimeHns_ - accumulatedPauseHns_;
    return active > 0 ? active : 0;
}

void Recorder::OnVideoFrame(ID3D11Texture2D* nv12Texture, int64_t captureTimeHns) {
    if (!recording_.load(std::memory_order_acquire) || paused_.load(std::memory_order_acquire)) {
        return;
    }

    int64_t ptsHns = ActiveTimeAtHns(captureTimeHns);

    // Hedef FPS sınırlaması (ör. 144Hz monitörde 60 FPS kayıt yaparken fazla kareleri düşür)
    const int64_t minIntervalHns = (frameDurationHns_ * 85) / 100;
    if (hasLastVideoPts_ && (ptsHns - lastVideoPtsHns_) < minIntervalHns) {
        droppedVideoFrames_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (hasLastVideoPts_ && ptsHns <= lastVideoPtsHns_) {
        ptsHns = lastVideoPtsHns_ + 1;
    }
    lastVideoPtsHns_ = ptsHns;
    hasLastVideoPts_ = true;

    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12Texture, 0, FALSE, &buffer))) {
        return;
    }

    ComPtr<IMF2DBuffer> buf2D;
    if (SUCCEEDED(buffer.As(&buf2D))) {
        DWORD contiguousLen = 0;
        if (SUCCEEDED(buf2D->GetContiguousLength(&contiguousLen))) {
            buffer->SetCurrentLength(contiguousLen);
        }
    }

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) {
        return;
    }
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(ptsHns);
    sample->SetSampleDuration(frameDurationHns_);

    std::lock_guard<std::mutex> lock(writerMutex_);
    if (sinkWriter_ && recording_.load(std::memory_order_acquire)) {
        if (SUCCEEDED(sinkWriter_->WriteSample(videoStreamIndex_, sample.Get()))) {
            encodedVideoFrames_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void Recorder::OnAudioChunk(
    const int16_t* pcmStereo, uint32_t frames, int64_t ptsHns, int64_t durationHns)
{
    if (!recording_.load(std::memory_order_acquire) || !hasAudioStream_) {
        return;
    }

    const DWORD byteLen = frames * AudioPipeline::kChannels * static_cast<DWORD>(sizeof(int16_t));
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateMemoryBuffer(byteLen, &buffer))) {
        return;
    }

    BYTE* dst = nullptr;
    if (FAILED(buffer->Lock(&dst, nullptr, nullptr))) {
        return;
    }
    std::memcpy(dst, pcmStereo, byteLen);
    buffer->Unlock();
    buffer->SetCurrentLength(byteLen);

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) {
        return;
    }
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(ptsHns);
    sample->SetSampleDuration(durationHns);

    std::lock_guard<std::mutex> lock(writerMutex_);
    if (sinkWriter_ && recording_.load(std::memory_order_acquire)) {
        sinkWriter_->WriteSample(audioStreamIndex_, sample.Get());
    }
}

RecordingStats Recorder::GetStats() const {
    RecordingStats st{};
    st.recording = recording_.load(std::memory_order_acquire);
    st.paused = paused_.load(std::memory_order_acquire);
    st.elapsedSeconds = st.recording ? (static_cast<double>(GetActiveTimeHns()) / 10'000'000.0) : 0.0;
    st.encodedVideoFrames = encodedVideoFrames_.load(std::memory_order_relaxed);
    st.droppedVideoFrames = droppedVideoFrames_.load(std::memory_order_relaxed);
    st.bitrateKbps = bitrateKbps_;
    st.hasAudio = hasAudioStream_;
    st.encoderName = encoderName_;
    st.outputFilePath = outputFilePath_;

    if (!outputFilePath_.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(outputFilePath_.c_str(), GetFileExInfoStandard, &fad)) {
            ULARGE_INTEGER sz{};
            sz.LowPart = fad.nFileSizeLow;
            sz.HighPart = fad.nFileSizeHigh;
            st.approxFileBytes = sz.QuadPart;
        }
        if (st.approxFileBytes == 0 && st.recording && st.elapsedSeconds > 0.25) {
            const double totalKbps = static_cast<double>(bitrateKbps_ + (hasAudioStream_ ? 192u : 0u));
            st.approxFileBytes = static_cast<uint64_t>(totalKbps * 125.0 * st.elapsedSeconds);
        }
    }

    {
        std::lock_guard<std::mutex> lock(warningMutex_);
        st.audioWarning = audioWarning_;
    }

    return st;
}

} // namespace winshot
