#pragma once

#include "common.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaptiv {

// Media Foundation ile sistemdeki bağlı video yakalama cihazlarını (webcam) listeler
std::vector<WebcamDeviceInfo> EnumerateWebcamDevices();

class WebcamPipeline {
public:
    WebcamPipeline() = default;
    ~WebcamPipeline();

    WebcamPipeline(const WebcamPipeline&) = delete;
    WebcamPipeline& operator=(const WebcamPipeline&) = delete;

    // Seçili kamerayı IMFSourceReader ile açar (Kapalı ise kamera hiç açılmaz, 0 kaynak ayırır)
    HRESULT Initialize(const std::wstring& deviceId, std::wstring& outError);
    void Start();
    void RequestStop() noexcept { running_.store(false, std::memory_order_release); }
    void Stop();

    bool IsEnabled() const noexcept { return initialized_; }

    // Yalnızca yeni bir kamera karesi geldiyse kopyalar; yeni kare yoksa kilitsiz anında false döner
    bool CopyLatestFrameIfNewer(
        uint64_t& inOutSeq,
        std::vector<uint8_t>& outBgra,
        uint32_t& outWidth,
        uint32_t& outHeight) const;

private:
    void CaptureThreadProc();
    void ReadActiveFormat();

    Microsoft::WRL::ComPtr<IMFMediaSource> mediaSource_;
    Microsoft::WRL::ComPtr<IMFSourceReader> reader_;

    bool initialized_ = false;
    bool isNv12_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    LONG stride_ = 0;

    std::atomic<bool> running_{ false };
    std::thread captureThread_;

    mutable std::mutex frameMutex_;
    std::vector<uint8_t> latestBgra_;
    uint32_t latestWidth_ = 0;
    uint32_t latestHeight_ = 0;
    std::atomic<uint64_t> frameSeq_{ 0 };
};

} // namespace kaptiv
