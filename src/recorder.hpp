#pragma once

#include "common.hpp"
#include "video_pipeline.hpp"
#include "audio_pipeline.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace winshot {

class Recorder {
public:
    using TargetClosedCallback = std::function<void()>;
    using AudioWarningCallback = std::function<void(const std::wstring& warning)>;

    Recorder();
    ~Recorder();

    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    HRESULT Start(
        const RecordingConfig& config,
        TargetClosedCallback onTargetClosed,
        AudioWarningCallback onAudioWarning,
        std::wstring& outError);
    void TogglePause();
    void Stop();
    void StopAsync(std::function<void()> onCompleted);

    bool IsRecording() const noexcept { return recording_.load(std::memory_order_acquire); }
    bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    bool IsStopping() const noexcept { return stopping_.load(std::memory_order_acquire); }
    bool LastStopTimedOut() const noexcept { return lastStopTimedOut_.load(std::memory_order_acquire); }
    void SetAudioGains(float loopbackGain, float micGain) noexcept { audio_.SetGains(loopbackGain, micGain); }
    float GetLoopbackLevel() const noexcept { return audio_.GetLoopbackLevel(); }
    float GetMicLevel() const noexcept { return audio_.GetMicLevel(); }
    RecordingStats GetStats() const;

    static std::wstring DetectHardwareEncoderName();

private:
    HRESULT InitializeSinkWriter(
        const RecordingConfig& config,
        const std::wstring& outputPath,
        uint32_t outW,
        uint32_t outH,
        std::wstring& outError);

    void OnVideoFrame(ID3D11Texture2D* nv12Texture, int64_t captureTimeHns);
    void OnAudioChunk(const int16_t* pcmStereo, uint32_t frames, int64_t ptsHns, int64_t durationHns);

    int64_t GetActiveTimeHns() const;
    int64_t ActiveTimeAtHns(int64_t rawNowHns) const;

    void StopInternal(bool finalizeSink);

    MasterClock clock_;
    VideoPipeline video_;
    AudioPipeline audio_;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    Microsoft::WRL::ComPtr<IMFSinkWriter> sinkWriter_;
    DWORD videoStreamIndex_ = 0;
    DWORD audioStreamIndex_ = 0;
    bool hasAudioStream_ = false;
    bool mfStarted_ = false;

    uint32_t fps_ = 60;
    uint32_t bitrateKbps_ = 12000;
    int64_t frameDurationHns_ = 166'667LL;

    mutable std::mutex timeMutex_;
    int64_t startTimeHns_ = 0;
    int64_t pauseStartHns_ = 0;
    int64_t accumulatedPauseHns_ = 0;

    std::mutex writerMutex_;
    bool hasLastVideoPts_ = false;
    int64_t lastVideoPtsHns_ = 0;

    std::atomic<bool> recording_{ false };
    std::atomic<bool> paused_{ false };
    std::atomic<bool> stopping_{ false };
    std::atomic<bool> lastStopTimedOut_{ false };
    std::atomic<uint64_t> encodedVideoFrames_{ 0 };
    std::atomic<uint64_t> droppedVideoFrames_{ 0 };

    std::mutex stopThreadMutex_;
    std::thread stopThread_;

    mutable std::mutex warningMutex_;
    std::wstring audioWarning_;

    std::wstring encoderName_;
    std::wstring outputFilePath_;
};

} // namespace winshot
