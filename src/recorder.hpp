#pragma once

#include "common.hpp"
#include "video_pipeline.hpp"
#include "audio_pipeline.hpp"
#include "webcam_pipeline.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace kaptiv {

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
    void ForceResetStoppingState() noexcept;

    bool IsRecording() const noexcept { return recording_.load(std::memory_order_acquire); }
    bool IsPaused() const noexcept { return paused_.load(std::memory_order_acquire); }
    bool IsStopping() const noexcept { return stopping_.load(std::memory_order_acquire); }
    bool LastStopTimedOut() const noexcept { return lastStopTimedOut_.load(std::memory_order_acquire); }

    void SetAudioGains(float loopbackGain, float micGain) noexcept;
    void SetPreferredEncoderMode(EncoderMode mode);
    float GetLoopbackLevel() const noexcept;
    float GetMicLevel() const noexcept;
    RecordingStats GetStats() const;

    static std::wstring DetectHardwareEncoderName();

    struct ActiveSession;

private:
    HRESULT InitializeSinkWriter(
        const std::shared_ptr<ActiveSession>& session,
        const RecordingConfig& config,
        const std::wstring& outputPath,
        uint32_t outW,
        uint32_t outH,
        std::wstring& outError);

    void OnVideoFrame(const std::shared_ptr<ActiveSession>& session, ID3D11Texture2D* nv12Texture, int64_t captureTimeHns);
    void OnAudioChunk(const std::shared_ptr<ActiveSession>& session, const int16_t* pcmStereo, uint32_t frames, int64_t ptsHns, int64_t durationHns);

    int64_t GetActiveTimeHns() const;
    int64_t ActiveTimeAtHns(int64_t rawNowHns) const;

    MasterClock clock_;
    bool mfStarted_ = false;

    mutable std::mutex sessionMutex_;
    std::shared_ptr<ActiveSession> activeSession_;

    uint32_t fps_ = 60;
    uint32_t bitrateKbps_ = 12000;
    bool hasAudioStream_ = false;
    int64_t frameDurationHns_ = 166'667LL;

    mutable std::mutex timeMutex_;
    int64_t startTimeHns_ = 0;
    int64_t pauseStartHns_ = 0;
    int64_t accumulatedPauseHns_ = 0;

    std::atomic<bool> stopRequested_{ false };
    std::atomic<bool> recording_{ false };
    std::atomic<bool> paused_{ false };
    std::atomic<bool> stopping_{ false };
    std::atomic<bool> lastStopTimedOut_{ false };
    std::atomic<uint64_t> lastEncodedVideoFrames_{ 0 };
    std::atomic<uint64_t> lastDroppedVideoFrames_{ 0 };
    std::shared_ptr<std::atomic<bool>> aliveToken_;

    mutable std::mutex warningMutex_;
    std::wstring audioWarning_;

    mutable std::mutex encoderNameMutex_;
    std::wstring hardwareEncoderName_;
    std::wstring encoderName_;
    std::wstring outputFilePath_;
};

} // namespace kaptiv
