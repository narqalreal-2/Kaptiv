#include "recorder.hpp"

#include <codecapi.h>
#include <knownfolders.h>
#include <mferror.h>
#include <mftransform.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace kaptiv {

struct Recorder::ActiveSession {
    std::atomic<bool> stopRequested{ false };
    VideoPipeline video;
    AudioPipeline audio;

    std::mutex writerMutex;
    ComPtr<IMFDXGIDeviceManager> dxgiManager;
    ComPtr<IMFSinkWriter> sinkWriter;
    DWORD videoStreamIndex = 0;
    DWORD audioStreamIndex = 0;
    bool hasAudioStream = false;
};

namespace {

constexpr DWORD kStopFinalizeTimeoutMs = 2500;

std::wstring GetDebugLogPath() {
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        std::wstring dir = std::wstring(appData) + L"\\Kaptiv";
        CoTaskMemFree(appData);
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        return dir + L"\\kaptiv_debug.log";
    }
    return {};
}

// Son durdurma oturumunun adım adım zaman damgalı tanı kaydı (OutputDebugStringW + %APPDATA%\Kaptiv\kaptiv_debug.log)
void LogStopStep(const wchar_t* step, bool resetFile = false) {
    static std::mutex logMutex;
    std::lock_guard<std::mutex> lock(logMutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[256]{};
    swprintf_s(line, L"[%02u:%02u:%02u.%03u] [Kaptiv::Stop] %s\r\n",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, step);

    OutputDebugStringW(line);

    const std::wstring path = GetDebugLogPath();
    if (path.empty()) return;

    const DWORD disposition = resetFile ? CREATE_ALWAYS : OPEN_ALWAYS;
    HANDLE h = CreateFileW(
        path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        if (!resetFile) {
            SetFilePointer(h, 0, nullptr, FILE_END);
        }
        const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (utf8Len > 1) {
            std::string utf8(static_cast<size_t>(utf8Len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8.data(), utf8Len - 1, nullptr, nullptr);
            DWORD written = 0;
            WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        }
        CloseHandle(h);
    }
}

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
    swprintf_s(fileName, L"Kaptiv_%04u%02u%02u_%02u%02u%02u.mp4",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    return dir.empty() ? std::wstring(fileName) : (dir + L"\\" + fileName);
}

struct TeardownSignal {
    HANDLE doneEvent = nullptr;
    ~TeardownSignal() {
        if (doneEvent) {
            CloseHandle(doneEvent);
            doneEvent = nullptr;
        }
    }
};

void RunSessionTeardownDetached(
    std::shared_ptr<Recorder::ActiveSession> session,
    bool finalizeSink,
    std::shared_ptr<TeardownSignal> signal)
{
    std::thread([session = std::move(session), finalizeSink, signal = std::move(signal)]() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            if (session) {
                LogStopStep(L"VideoStop:Start");
                session->video.Stop();
                LogStopStep(L"VideoStop:Done");

                LogStopStep(L"AudioStop:Start");
                session->audio.Stop();
                LogStopStep(L"AudioStop:Done");

                std::lock_guard<std::mutex> lock(session->writerMutex);
                if (session->sinkWriter) {
                    if (finalizeSink) {
                        LogStopStep(L"Flush:Start");
                        session->sinkWriter->Flush(static_cast<DWORD>(MF_SINK_WRITER_ALL_STREAMS));
                        LogStopStep(L"Flush:Done");

                        LogStopStep(L"Finalize:Start");
                        session->sinkWriter->Finalize();
                        LogStopStep(L"Finalize:Done");
                    }
                    session->sinkWriter.Reset();
                }
                session->dxgiManager.Reset();
            }
        } catch (...) {
            LogStopStep(L"Teardown:ExceptionCaught");
        }

        if (signal && signal->doneEvent) {
            SetEvent(signal->doneEvent);
        }
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
    }).detach();
}

} // namespace

Recorder::Recorder()
    : aliveToken_(std::make_shared<std::atomic<bool>>(true))
{
    mfStarted_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    encoderName_ = DetectHardwareEncoderName();
}

Recorder::~Recorder() {
    if (aliveToken_) {
        aliveToken_->store(false, std::memory_order_release);
    }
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
    stopRequested_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);
    lastStopTimedOut_.store(false, std::memory_order_release);
    hasLastVideoPts_ = false;
    lastVideoPtsHns_ = 0;
    hasAudioStream_ = false;
    {
        std::lock_guard<std::mutex> lock(warningMutex_);
        audioWarning_.clear();
    }

    // Her kayıt için tamamen sıfırdan izole oturum (VideoPipeline + AudioPipeline + DXGI + SinkWriter)
    auto session = std::make_shared<ActiveSession>();
    std::weak_ptr<ActiveSession> weakSession = session;

    HRESULT hr = session->video.Initialize(
        config.source,
        config.targetWidth,
        config.targetHeight,
        fps_,
        clock_,
        [this, weakSession](ID3D11Texture2D* tex, int64_t ts) {
            if (auto s = weakSession.lock()) {
                OnVideoFrame(s, tex, ts);
            }
        },
        std::move(onTargetClosed),
        outError);
    if (FAILED(hr)) {
        return hr;
    }

    hr = session->audio.Initialize(
        config.loopbackDeviceId,
        config.micDeviceId,
        config.loopbackGain,
        config.micGain,
        [this, weakSession](const int16_t* pcm, uint32_t frames, int64_t pts, int64_t dur) {
            if (auto s = weakSession.lock()) {
                OnAudioChunk(s, pcm, frames, pts, dur);
            }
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
        session->video.Stop();
        return hr;
    }

    session->hasAudioStream = session->audio.HasAudio();
    hasAudioStream_ = session->hasAudioStream;
    outputFilePath_ = BuildOutputFilePath(config.outputFolder);

    hr = InitializeSinkWriter(
        session,
        config,
        outputFilePath_,
        session->video.OutputWidth(),
        session->video.OutputHeight(),
        outError);
    if (FAILED(hr)) {
        session->video.Stop();
        session->audio.Stop();
        return hr;
    }

    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        activeSession_ = session;
    }

    {
        std::lock_guard<std::mutex> lock(timeMutex_);
        startTimeHns_ = clock_.NowHns();
        pauseStartHns_ = 0;
        accumulatedPauseHns_ = 0;
    }

    paused_.store(false, std::memory_order_release);
    recording_.store(true, std::memory_order_release);

    session->video.Start();
    session->audio.Start();
    return S_OK;
}

HRESULT Recorder::InitializeSinkWriter(
    const std::shared_ptr<ActiveSession>& session,
    const RecordingConfig& config,
    const std::wstring& outputPath,
    uint32_t outW,
    uint32_t outH,
    std::wstring& outError)
{
    UINT resetToken = 0;
    HRESULT hr = MFCreateDXGIDeviceManager(&resetToken, &session->dxgiManager);
    if (FAILED(hr)) {
        outError = FormatHrError(L"IMFDXGIDeviceManager oluşturulamadı", hr);
        return hr;
    }

    hr = session->dxgiManager->ResetDevice(session->video.GetD3DDevice(), resetToken);
    if (FAILED(hr)) {
        outError = FormatHrError(L"D3D11 cihazı DXGI yöneticisine bağlanamadı", hr);
        return hr;
    }

    ComPtr<IMFAttributes> attrs;
    hr = MFCreateAttributes(&attrs, 6);
    if (FAILED(hr)) return hr;

    // Zero-copy GPU hattı + Donanım H.264 MFT + Çökme güvenli Fragmented MP4
    attrs->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, session->dxgiManager.Get());
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);

    hr = MFCreateSinkWriterFromURL(outputPath.c_str(), nullptr, attrs.Get(), &session->sinkWriter);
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
    videoOut->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, fps_ * 2u);

    hr = session->sinkWriter->AddStream(videoOut.Get(), &session->videoStreamIndex);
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

    hr = session->sinkWriter->SetInputMediaType(session->videoStreamIndex, videoIn.Get(), nullptr);
    if (FAILED(hr)) {
        outError = FormatHrError(L"NV12 video girişi H.264 kodlayıcıya bağlanamadı", hr);
        return hr;
    }

    // 3. Ses Akışı: 48 kHz Stereo PCM -> AAC 192 kbps
    if (session->hasAudioStream) {
        ComPtr<IMFMediaType> audioOut;
        hr = MFCreateMediaType(&audioOut);
        if (FAILED(hr)) return hr;

        audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, AudioPipeline::kSampleRate);
        audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, AudioPipeline::kChannels);
        audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
        audioOut->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        audioOut->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

        hr = session->sinkWriter->AddStream(audioOut.Get(), &session->audioStreamIndex);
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

        hr = session->sinkWriter->SetInputMediaType(session->audioStreamIndex, audioIn.Get(), nullptr);
        if (FAILED(hr)) {
            outError = FormatHrError(L"PCM ses girişi AAC kodlayıcıya bağlanamadı", hr);
            return hr;
        }
    }

    hr = session->sinkWriter->BeginWriting();
    if (FAILED(hr)) {
        outError = FormatHrError(L"SinkWriter::BeginWriting başarısız", hr);
        return hr;
    }

    return S_OK;
}

void Recorder::TogglePause() {
    if (!recording_.load(std::memory_order_acquire) || stopRequested_.load(std::memory_order_acquire)) {
        return;
    }

    std::shared_ptr<ActiveSession> session;
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        session = activeSession_;
    }

    std::lock_guard<std::mutex> lock(timeMutex_);
    const int64_t now = clock_.NowHns();
    if (!paused_.load(std::memory_order_relaxed)) {
        pauseStartHns_ = now;
        paused_.store(true, std::memory_order_release);
        if (session) session->audio.SetPaused(true);
    } else {
        accumulatedPauseHns_ += (now - pauseStartHns_);
        pauseStartHns_ = 0;
        paused_.store(false, std::memory_order_release);
        if (session) session->audio.SetPaused(false);
    }
}

void Recorder::Stop() {
    stopRequested_.store(true, std::memory_order_release);
    const bool wasRecording = recording_.exchange(false, std::memory_order_acq_rel);
    paused_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);

    std::shared_ptr<ActiveSession> session;
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        session = std::move(activeSession_);
    }
    if (!session) return;

    LogStopStep(L"StopSync:Begin", true);
    session->stopRequested.store(true, std::memory_order_release);
    session->video.RequestStop();
    session->audio.RequestStop();

    auto signal = std::make_shared<TeardownSignal>();
    signal->doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    RunSessionTeardownDetached(std::move(session), wasRecording, signal);

    if (signal->doneEvent) {
        const DWORD w = WaitForSingleObject(signal->doneEvent, kStopFinalizeTimeoutMs);
        lastStopTimedOut_.store(w != WAIT_OBJECT_0, std::memory_order_release);
        LogStopStep(w == WAIT_OBJECT_0 ? L"StopSync:Done" : L"StopSync:Timeout(2500ms)");
    }
}

void Recorder::StopAsync(std::function<void()> onCompleted) {
    // 1. Önce atomik stopRequested_ bayrağını set et (kilit almadan anında tüm yazımları kes)
    stopRequested_.store(true, std::memory_order_release);
    const bool wasRecording = recording_.exchange(false, std::memory_order_acq_rel);
    paused_.store(false, std::memory_order_release);

    std::shared_ptr<ActiveSession> session;
    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        session = std::move(activeSession_);
    }

    if (!wasRecording || !session) {
        stopping_.store(false, std::memory_order_release);
        if (onCompleted) {
            onCompleted();
        }
        return;
    }

    stopping_.store(true, std::memory_order_release);
    lastStopTimedOut_.store(false, std::memory_order_release);

    LogStopStep(L"StopAsync:Begin", true);

    // 2. Capture döngülerine kilitsiz erken durdurma sinyali gönder
    session->stopRequested.store(true, std::memory_order_release);
    session->video.RequestStop();
    session->audio.RequestStop();

    // 3. VideoStop + AudioStop + Flush + Finalize tamamen detached worker'da çalışır;
    //    2.5 sn içinde bitmezse arayüze derhal WM_APP_STOP_FINISHED bildirimi gönderilir
    auto signal = std::make_shared<TeardownSignal>();
    signal->doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    RunSessionTeardownDetached(std::move(session), true, signal);

    auto alive = aliveToken_;
    std::thread([this, alive, signal, cb = std::move(onCompleted)]() {
        bool timedOut = false;
        if (signal && signal->doneEvent) {
            const DWORD w = WaitForSingleObject(signal->doneEvent, kStopFinalizeTimeoutMs);
            timedOut = (w != WAIT_OBJECT_0);
        }

        if (timedOut) {
            LogStopStep(L"StopAsync:Timeout(2500ms) -> NotifyUI");
        } else {
            LogStopStep(L"StopAsync:Completed -> NotifyUI");
        }

        if (alive && alive->load(std::memory_order_acquire)) {
            lastStopTimedOut_.store(timedOut, std::memory_order_release);
            stopping_.store(false, std::memory_order_release);
            if (cb) {
                cb();
            }
        }
    }).detach();
}

void Recorder::ForceResetStoppingState() noexcept {
    stopRequested_.store(true, std::memory_order_release);
    recording_.store(false, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);
    lastStopTimedOut_.store(true, std::memory_order_release);
    LogStopStep(L"Watchdog(4000ms):ForceResetStoppingState");
}

void Recorder::SetAudioGains(float loopbackGain, float micGain) noexcept {
    std::lock_guard<std::mutex> lock(sessionMutex_);
    if (activeSession_) {
        activeSession_->audio.SetGains(loopbackGain, micGain);
    }
}

float Recorder::GetLoopbackLevel() const noexcept {
    std::lock_guard<std::mutex> lock(sessionMutex_);
    return activeSession_ ? activeSession_->audio.GetLoopbackLevel() : 0.0f;
}

float Recorder::GetMicLevel() const noexcept {
    std::lock_guard<std::mutex> lock(sessionMutex_);
    return activeSession_ ? activeSession_->audio.GetMicLevel() : 0.0f;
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

void Recorder::OnVideoFrame(
    const std::shared_ptr<ActiveSession>& session,
    ID3D11Texture2D* nv12Texture,
    int64_t captureTimeHns)
{
    if (!session ||
        session->stopRequested.load(std::memory_order_acquire) ||
        stopRequested_.load(std::memory_order_acquire) ||
        !recording_.load(std::memory_order_acquire) ||
        paused_.load(std::memory_order_acquire))
    {
        return;
    }

    int64_t ptsHns = ActiveTimeAtHns(captureTimeHns);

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

    // Durdurma veya eş zamanlı ses yazımı sırasında asla bloklama: try_to_lock
    std::unique_lock<std::mutex> lock(session->writerMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        droppedVideoFrames_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (session->sinkWriter &&
        !session->stopRequested.load(std::memory_order_acquire) &&
        recording_.load(std::memory_order_acquire))
    {
        if (SUCCEEDED(session->sinkWriter->WriteSample(session->videoStreamIndex, sample.Get()))) {
            encodedVideoFrames_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void Recorder::OnAudioChunk(
    const std::shared_ptr<ActiveSession>& session,
    const int16_t* pcmStereo,
    uint32_t frames,
    int64_t ptsHns,
    int64_t durationHns)
{
    if (!session ||
        !session->hasAudioStream ||
        session->stopRequested.load(std::memory_order_acquire) ||
        stopRequested_.load(std::memory_order_acquire) ||
        !recording_.load(std::memory_order_acquire))
    {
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

    // Kilit çakışmasında asla sonsuz bekleme: try_to_lock
    std::unique_lock<std::mutex> lock(session->writerMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }

    if (session->sinkWriter &&
        !session->stopRequested.load(std::memory_order_acquire) &&
        recording_.load(std::memory_order_acquire))
    {
        session->sinkWriter->WriteSample(session->audioStreamIndex, sample.Get());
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

} // namespace kaptiv
