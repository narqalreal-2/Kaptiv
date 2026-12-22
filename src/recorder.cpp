#include "recorder.hpp"

#include <codecapi.h>
#include <knownfolders.h>
#include <mferror.h>
#include <mftransform.h>
#include <shlobj.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace kaptiv {

struct Recorder::ActiveSession {
    struct QueuedSample {
        bool isVideo = false;
        DWORD streamIndex = 0;
        ComPtr<IMFSample> sample;
        ComPtr<ID3D11Texture2D> gpuRef;
    };

    static constexpr size_t kMaxVideoQueue = 14;
    static constexpr size_t kMaxAudioQueue = 128;

    std::atomic<bool> stopRequested{ false };
    VideoPipeline video;
    AudioPipeline audio;
    WebcamPipeline webcam;

    EncoderMode encoderMode = EncoderMode::Auto;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;

    ComPtr<IMFDXGIDeviceManager> dxgiManager;
    ComPtr<IMFSinkWriter> sinkWriter;
    ComPtr<ID3D11Texture2D> swStagingTex;
    DWORD videoStreamIndex = 0;
    DWORD audioStreamIndex = 0;
    bool hasAudioStream = false;

    // Tek tüketicili yazıcı kuyruğu (mikrosaniyelik kilit: sadece push/pop)
    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::deque<QueuedSample> queue;
    size_t queuedVideoCount = 0;
    size_t queuedAudioCount = 0;
    bool queueClosed = false;
    std::thread writerThread;

    // Video monotonik QPC PTS takibi
    std::mutex videoPtsMutex;
    bool hasLastVideoPts = false;
    int64_t lastVideoPtsHns = 0;

    // Yazılım kodlayıcı CPU staging kilidi
    std::mutex swStagingMutex;

    std::atomic<uint64_t> encodedVideoFrames{ 0 };
    std::atomic<uint64_t> droppedVideoFrames{ 0 };
};

namespace {

constexpr DWORD kStopFinalizeTimeoutMs = 3000;
constexpr wchar_t kSoftwareEncoderDisplayName[] = L"Microsoft H.264 (Yazılım)";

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

void WriterThreadProc(std::shared_ptr<Recorder::ActiveSession> session) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    while (session) {
        Recorder::ActiveSession::QueuedSample item{};
        {
            std::unique_lock<std::mutex> lock(session->queueMutex);
            session->queueCv.wait(lock, [&session]() {
                return !session->queue.empty() || session->queueClosed;
            });

            if (session->queue.empty() && session->queueClosed) {
                break;
            }

            item = std::move(session->queue.front());
            session->queue.pop_front();
            if (item.isVideo) {
                if (session->queuedVideoCount > 0) --session->queuedVideoCount;
            } else {
                if (session->queuedAudioCount > 0) --session->queuedAudioCount;
            }
        }

        if (session->sinkWriter && item.sample) {
            const HRESULT hr = session->sinkWriter->WriteSample(item.streamIndex, item.sample.Get());
            if (item.isVideo && SUCCEEDED(hr)) {
                session->encodedVideoFrames.fetch_add(1, std::memory_order_relaxed);
            }
        }
        // item.sample ve item.gpuRef burada serbest bırakılır (kilit dışında)
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

void RunSessionTeardownDetached(
    std::shared_ptr<Recorder::ActiveSession> session,
    bool finalizeSink,
    std::shared_ptr<TeardownSignal> signal)
{
    std::thread([session = std::move(session), finalizeSink, signal = std::move(signal)]() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            if (session) {
                // 1. Yakalama kaynaklarını durdur (D3D11 cihazı kuyruk boşalana kadar canlı kalır)
                LogStopStep(L"VideoStopCapture:Start");
                session->video.StopCapture();
                LogStopStep(L"VideoStopCapture:Done");

                LogStopStep(L"WebcamStop:Start");
                session->webcam.Stop();
                LogStopStep(L"WebcamStop:Done");

                LogStopStep(L"AudioStop:Start");
                session->audio.Stop();
                LogStopStep(L"AudioStop:Done");

                // 2. Writer Thread kuyruktaki tüm kalan video/ses örneklerini bitirsin (drain)
                LogStopStep(L"WriterDrain:Start");
                {
                    std::lock_guard<std::mutex> lock(session->queueMutex);
                    session->queueClosed = true;
                }
                session->queueCv.notify_all();
                if (session->writerThread.joinable()) {
                    session->writerThread.join();
                }
                LogStopStep(L"WriterDrain:Done");

                // 3. Tek yazıcı kapandığı için SinkWriter üzerinde yarış koşulu olmadan Flush + Finalize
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
                session->swStagingTex.Reset();
                session->dxgiManager.Reset();

                // 4. D3D11 kaynaklarını güvenle serbest bırak
                LogStopStep(L"VideoReleaseDevice:Start");
                session->video.Stop();
                LogStopStep(L"VideoReleaseDevice:Done");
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

// Yazılım H.264 MFT (CPU bellek arabelleği) için GPU NV12 -> CPU NV12 kopyası
HRESULT CreateSoftwareNv12Buffer(
    const std::shared_ptr<Recorder::ActiveSession>& session,
    ID3D11Texture2D* nv12Texture,
    ComPtr<IMFMediaBuffer>& outBuffer)
{
    ID3D11Device* dev = session->video.GetD3DDevice();
    ID3D11DeviceContext* ctx = session->video.GetD3DContext();
    if (!dev || !ctx || !nv12Texture) return E_POINTER;

    std::lock_guard<std::mutex> lock(session->swStagingMutex);

    const uint32_t w = session->outWidth;
    const uint32_t h = session->outHeight;
    if (!session->swStagingTex) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        HRESULT hr = dev->CreateTexture2D(&desc, nullptr, &session->swStagingTex);
        if (FAILED(hr)) return hr;
    }

    ctx->CopyResource(session->swStagingTex.Get(), nv12Texture);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = ctx->Map(session->swStagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return hr;

    const DWORD totalBytes = w * h * 3u / 2u;
    ComPtr<IMFMediaBuffer> memBuf;
    hr = MFCreateMemoryBuffer(totalBytes, &memBuf);
    if (SUCCEEDED(hr)) {
        BYTE* dst = nullptr;
        hr = memBuf->Lock(&dst, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            const BYTE* srcBase = static_cast<const BYTE*>(mapped.pData);
            // Y düzlemi (h satır)
            for (uint32_t y = 0; y < h; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * w,
                            srcBase + static_cast<size_t>(y) * mapped.RowPitch,
                            w);
            }
            // UV düzlemi (h / 2 satır)
            BYTE* dstUv = dst + static_cast<size_t>(w) * h;
            const BYTE* srcUv = srcBase + static_cast<size_t>(h) * mapped.RowPitch;
            const uint32_t uvRows = h / 2u;
            for (uint32_t y = 0; y < uvRows; ++y) {
                std::memcpy(dstUv + static_cast<size_t>(y) * w,
                            srcUv + static_cast<size_t>(y) * mapped.RowPitch,
                            w);
            }
            memBuf->Unlock();
            memBuf->SetCurrentLength(totalBytes);
            outBuffer = std::move(memBuf);
        }
    }

    ctx->Unmap(session->swStagingTex.Get(), 0);
    return hr;
}

} // namespace

Recorder::Recorder()
    : aliveToken_(std::make_shared<std::atomic<bool>>(true))
{
    mfStarted_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    hardwareEncoderName_ = DetectHardwareEncoderName();
    encoderName_ = hardwareEncoderName_;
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

void Recorder::SetPreferredEncoderMode(EncoderMode mode) {
    std::lock_guard<std::mutex> lock(encoderNameMutex_);
    encoderName_ = (mode == EncoderMode::Software) ? kSoftwareEncoderDisplayName : hardwareEncoderName_;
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

    std::wstring name = kSoftwareEncoderDisplayName;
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
    lastEncodedVideoFrames_.store(0, std::memory_order_relaxed);
    lastDroppedVideoFrames_.store(0, std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_release);
    stopping_.store(false, std::memory_order_release);
    lastStopTimedOut_.store(false, std::memory_order_release);
    hasAudioStream_ = false;
    SetPreferredEncoderMode(config.encoderMode);
    {
        std::lock_guard<std::mutex> lock(warningMutex_);
        audioWarning_.clear();
    }

    // Her kayıt için tamamen sıfırdan izole oturum (VideoPipeline + AudioPipeline + WriterQueue + SinkWriter)
    auto session = std::make_shared<ActiveSession>();
    session->encoderMode = config.encoderMode;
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

    session->outWidth = session->video.OutputWidth();
    session->outHeight = session->video.OutputHeight();

    // İsteğe bağlı Webcam (yalnızca kullanıcı bir kamera seçtiyse kayıt başlarken açılır)
    auto warnCbCopy = onAudioWarning;
    if (!config.webcamDeviceId.empty() && config.webcamDeviceId != kWebcamDisabledId) {
        std::wstring camErr;
        if (SUCCEEDED(session->webcam.Initialize(config.webcamDeviceId, camErr)) && session->webcam.IsEnabled()) {
            session->video.SetWebcamOverlay(&session->webcam, config.webcamPosition, config.webcamSize);
        } else {
            const std::wstring camWarn = L"Kamera açılamadı (" + camErr + L"); kayıt kamerasız devam ediyor.";
            {
                std::lock_guard<std::mutex> lock(warningMutex_);
                audioWarning_ = camWarn;
            }
            if (warnCbCopy) {
                warnCbCopy(camWarn);
            }
        }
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
        session->webcam.Stop();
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
        session->outWidth,
        session->outHeight,
        outError);
    if (FAILED(hr)) {
        session->webcam.Stop();
        session->video.Stop();
        session->audio.Stop();
        return hr;
    }

    // Tek tüketicili Writer Thread'i başlat
    session->writerThread = std::thread(WriterThreadProc, session);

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

    if (session->webcam.IsEnabled()) {
        session->webcam.Start();
    }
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
    const bool useHardware = (config.encoderMode == EncoderMode::Auto);

    ComPtr<IMFAttributes> attrs;
    HRESULT hr = MFCreateAttributes(&attrs, 6);
    if (FAILED(hr)) return hr;

    if (useHardware) {
        UINT resetToken = 0;
        hr = MFCreateDXGIDeviceManager(&resetToken, &session->dxgiManager);
        if (FAILED(hr)) {
            outError = FormatHrError(L"IMFDXGIDeviceManager oluşturulamadı", hr);
            return hr;
        }

        hr = session->dxgiManager->ResetDevice(session->video.GetD3DDevice(), resetToken);
        if (FAILED(hr)) {
            outError = FormatHrError(L"D3D11 cihazı DXGI yöneticisine bağlanamadı", hr);
            return hr;
        }

        // Zero-copy GPU hattı + Donanım H.264 MFT
        attrs->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, session->dxgiManager.Get());
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    } else {
        // Yazılım kodlayıcı (Microsoft H.264 Video Encoder MFT)
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
    }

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

    // 2. Video Giriş Akışı: NV12 (BT.709)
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
    if (!useHardware) {
        videoIn->SetUINT32(MF_MT_DEFAULT_STRIDE, outW);
    }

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

    lastEncodedVideoFrames_.store(session->encodedVideoFrames.load(std::memory_order_relaxed), std::memory_order_relaxed);
    lastDroppedVideoFrames_.store(session->droppedVideoFrames.load(std::memory_order_relaxed), std::memory_order_relaxed);

    LogStopStep(L"StopSync:Begin", true);
    session->stopRequested.store(true, std::memory_order_release);
    session->video.RequestStop();
    session->webcam.RequestStop();
    session->audio.RequestStop();

    auto signal = std::make_shared<TeardownSignal>();
    signal->doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    RunSessionTeardownDetached(std::move(session), wasRecording, signal);

    if (signal->doneEvent) {
        const DWORD w = WaitForSingleObject(signal->doneEvent, kStopFinalizeTimeoutMs);
        lastStopTimedOut_.store(w != WAIT_OBJECT_0, std::memory_order_release);
        LogStopStep(w == WAIT_OBJECT_0 ? L"StopSync:Done" : L"StopSync:Timeout(3000ms)");
    }
}

void Recorder::StopAsync(std::function<void()> onCompleted) {
    // 1. Önce atomik stopRequested_ bayrağını set et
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

    lastEncodedVideoFrames_.store(session->encodedVideoFrames.load(std::memory_order_relaxed), std::memory_order_relaxed);
    lastDroppedVideoFrames_.store(session->droppedVideoFrames.load(std::memory_order_relaxed), std::memory_order_relaxed);

    stopping_.store(true, std::memory_order_release);
    lastStopTimedOut_.store(false, std::memory_order_release);

    LogStopStep(L"StopAsync:Begin", true);

    // 2. Capture döngülerine kilitsiz erken durdurma sinyali gönder
    session->stopRequested.store(true, std::memory_order_release);
    session->video.RequestStop();
    session->webcam.RequestStop();
    session->audio.RequestStop();

    // 3. VideoStopCapture -> AudioStop -> WriterDrain -> Flush -> Finalize detached worker'da;
    //    en fazla 3 sn içinde arayüze kesin olarak WM_APP_STOP_FINISHED bildirimi gönderilir
    auto signal = std::make_shared<TeardownSignal>();
    signal->doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    auto sessionForCounts = session;
    RunSessionTeardownDetached(std::move(session), true, signal);

    auto alive = aliveToken_;
    std::thread([this, alive, signal, sessionForCounts, cb = std::move(onCompleted)]() {
        bool timedOut = false;
        if (signal && signal->doneEvent) {
            const DWORD w = WaitForSingleObject(signal->doneEvent, kStopFinalizeTimeoutMs);
            timedOut = (w != WAIT_OBJECT_0);
        }

        if (timedOut) {
            LogStopStep(L"StopAsync:Timeout(3000ms) -> NotifyUI");
        } else {
            LogStopStep(L"StopAsync:Completed -> NotifyUI");
        }

        if (alive && alive->load(std::memory_order_acquire)) {
            if (sessionForCounts) {
                lastEncodedVideoFrames_.store(
                    sessionForCounts->encodedVideoFrames.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
                lastDroppedVideoFrames_.store(
                    sessionForCounts->droppedVideoFrames.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
            }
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

    // QPC tabanlı kesin monotonik PTS (100 ns birimi):
    // pts = max(pts, lastPts + frameDuration / 2)
    int64_t ptsHns = ActiveTimeAtHns(captureTimeHns);
    {
        std::lock_guard<std::mutex> ptsLock(session->videoPtsMutex);
        if (session->hasLastVideoPts) {
            // Yüksek Hz monitörde (ör. 144/240 Hz -> 60 FPS) gerçek zamandan ileri kaymayı engelle
            if ((session->lastVideoPtsHns - ptsHns) > frameDurationHns_) {
                session->droppedVideoFrames.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            const int64_t minNextPts = session->lastVideoPtsHns + std::max<int64_t>(1, frameDurationHns_ / 2);
            ptsHns = std::max(ptsHns, minNextPts);
        }
        session->lastVideoPtsHns = ptsHns;
        session->hasLastVideoPts = true;
    }

    ComPtr<IMFMediaBuffer> buffer;
    ComPtr<ID3D11Texture2D> gpuRef;
    if (session->encoderMode == EncoderMode::Software) {
        if (FAILED(CreateSoftwareNv12Buffer(session, nv12Texture, buffer)) || !buffer) {
            return;
        }
    } else {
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
        gpuRef = nv12Texture;
    }

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) {
        return;
    }
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(ptsHns);
    sample->SetSampleDuration(frameDurationHns_);

    // Kuyruğa mikrosaniyelik kilitle it ve hemen dön (WriteSample tek Writer Thread'de çalışır)
    bool pushed = false;
    {
        std::lock_guard<std::mutex> lock(session->queueMutex);
        if (!session->queueClosed && !session->stopRequested.load(std::memory_order_acquire)) {
            if (session->queuedVideoCount < ActiveSession::kMaxVideoQueue) {
                ActiveSession::QueuedSample item{};
                item.isVideo = true;
                item.streamIndex = session->videoStreamIndex;
                item.sample = std::move(sample);
                item.gpuRef = std::move(gpuRef);
                session->queue.push_back(std::move(item));
                ++session->queuedVideoCount;
                pushed = true;
            } else {
                session->droppedVideoFrames.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    if (pushed) {
        session->queueCv.notify_one();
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

    // Kuyruğa mikrosaniyelik kilitle it ve hemen dön
    bool pushed = false;
    {
        std::lock_guard<std::mutex> lock(session->queueMutex);
        if (!session->queueClosed && !session->stopRequested.load(std::memory_order_acquire)) {
            if (session->queuedAudioCount < ActiveSession::kMaxAudioQueue) {
                ActiveSession::QueuedSample item{};
                item.isVideo = false;
                item.streamIndex = session->audioStreamIndex;
                item.sample = std::move(sample);
                session->queue.push_back(std::move(item));
                ++session->queuedAudioCount;
                pushed = true;
            }
        }
    }
    if (pushed) {
        session->queueCv.notify_one();
    }
}

RecordingStats Recorder::GetStats() const {
    RecordingStats st{};
    st.recording = recording_.load(std::memory_order_acquire);
    st.paused = paused_.load(std::memory_order_acquire);
    st.elapsedSeconds = st.recording ? (static_cast<double>(GetActiveTimeHns()) / 10'000'000.0) : 0.0;

    {
        std::lock_guard<std::mutex> lock(sessionMutex_);
        if (activeSession_) {
            st.encodedVideoFrames = activeSession_->encodedVideoFrames.load(std::memory_order_relaxed);
            st.droppedVideoFrames = activeSession_->droppedVideoFrames.load(std::memory_order_relaxed);
        } else {
            st.encodedVideoFrames = lastEncodedVideoFrames_.load(std::memory_order_relaxed);
            st.droppedVideoFrames = lastDroppedVideoFrames_.load(std::memory_order_relaxed);
        }
    }

    st.bitrateKbps = bitrateKbps_;
    st.hasAudio = hasAudioStream_;
    {
        std::lock_guard<std::mutex> lock(encoderNameMutex_);
        st.encoderName = encoderName_;
    }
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
