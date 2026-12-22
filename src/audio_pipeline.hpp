#pragma once

#include "common.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaptiv {

std::vector<AudioDeviceInfo> EnumerateAudioDevices(bool isCapture);

class AudioPipeline {
public:
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kChannels = 2;
    static constexpr uint32_t kChunkFrames = 480; // 10 ms @ 48 kHz
    static constexpr int64_t kChunkDurationHns = 100'000LL;

    using ChunkCallback = std::function<void(const int16_t* pcmStereo, uint32_t frames, int64_t ptsHns, int64_t durationHns)>;
    using ActiveTimeProvider = std::function<int64_t()>;
    using WarningCallback = std::function<void(const std::wstring& message)>;

    AudioPipeline() = default;
    ~AudioPipeline();

    AudioPipeline(const AudioPipeline&) = delete;
    AudioPipeline& operator=(const AudioPipeline&) = delete;

    HRESULT Initialize(
        const std::wstring& loopbackDeviceId,
        const std::wstring& micDeviceId,
        float loopbackGain,
        float micGain,
        ChunkCallback onChunk,
        ActiveTimeProvider getActiveTimeHns,
        WarningCallback onWarning,
        std::wstring& outError);

    void Start();
    void SetPaused(bool paused) noexcept { paused_.store(paused, std::memory_order_release); }
    void RequestStop() noexcept { running_.store(false, std::memory_order_release); }
    void Stop();

    void SetGains(float loopbackGain, float micGain) noexcept {
        loopbackGain_.store(loopbackGain, std::memory_order_relaxed);
        micGain_.store(micGain, std::memory_order_relaxed);
    }

    float GetLoopbackLevel() const noexcept { return loopbackLevel_.load(std::memory_order_relaxed); }
    float GetMicLevel() const noexcept { return micLevel_.load(std::memory_order_relaxed); }
    bool HasAudio() const noexcept { return hasAnyStream_; }

private:
    void MixerThreadProc();

    std::wstring loopbackId_;
    std::wstring micId_;
    ChunkCallback onChunk_;
    ActiveTimeProvider getActiveTimeHns_;
    WarningCallback onWarning_;

    std::atomic<float> loopbackGain_{ 1.0f };
    std::atomic<float> micGain_{ 2.0f };
    std::atomic<float> loopbackLevel_{ 0.0f };
    std::atomic<float> micLevel_{ 0.0f };

    std::atomic<bool> running_{ false };
    std::atomic<bool> paused_{ false };
    bool hasAnyStream_ = false;
    std::thread worker_;
};

// Kayıt yokken canlı önizleme VU metreleri için ultra hafif WASAPI izleyici
class AudioMonitor {
public:
    AudioMonitor() = default;
    ~AudioMonitor();

    AudioMonitor(const AudioMonitor&) = delete;
    AudioMonitor& operator=(const AudioMonitor&) = delete;

    void Start(const std::wstring& loopbackDeviceId, const std::wstring& micDeviceId, float loopbackGain, float micGain);
    void Stop();

    void SetGains(float loopbackGain, float micGain) noexcept {
        loopbackGain_.store(loopbackGain, std::memory_order_relaxed);
        micGain_.store(micGain, std::memory_order_relaxed);
    }

    float GetLoopbackLevel() const noexcept { return loopbackLevel_.load(std::memory_order_relaxed); }
    float GetMicLevel() const noexcept { return micLevel_.load(std::memory_order_relaxed); }
    bool IsRunning() const noexcept { return running_.load(std::memory_order_acquire); }

private:
    void MonitorThreadProc();

    std::wstring loopbackId_;
    std::wstring micId_;

    std::atomic<float> loopbackGain_{ 1.0f };
    std::atomic<float> micGain_{ 2.0f };
    std::atomic<float> loopbackLevel_{ 0.0f };
    std::atomic<float> micLevel_{ 0.0f };

    std::atomic<bool> running_{ false };
    std::mutex lifecycleMutex_;
    std::thread worker_;
};

} // namespace kaptiv
