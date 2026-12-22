#pragma once

#include <windows.h>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>
#include <functional>

namespace kaptiv {

enum class CaptureSourceType {
    Monitor,
    Window
};

enum class EncoderMode {
    Auto = 0,     // Otomatik (NVENC / Donanım)
    Software = 1  // Yazılım (Microsoft H.264)
};

enum class WebcamPosition {
    BottomRight = 0, // Sağ Alt
    BottomLeft  = 1, // Sol Alt
    TopRight    = 2, // Sağ Üst
    TopLeft     = 3  // Sol Üst
};

enum class WebcamSize {
    Small  = 0, // ~%15 genişlik
    Medium = 1, // ~%20 genişlik (varsayılan)
    Large  = 2  // ~%25 genişlik
};

struct WebcamDeviceInfo {
    std::wstring id;    // Sembolik bağlantı veya kWebcamDisabledId
    std::wstring name;
};

inline constexpr wchar_t kWebcamDisabledId[] = L"__DISABLED__";

struct CaptureSource {
    CaptureSourceType type = CaptureSourceType::Monitor;
    HMONITOR monitor = nullptr;
    HWND window = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    std::wstring label;
};

struct AudioDeviceInfo {
    std::wstring id;    // Boş = Varsayılan, L"__DISABLED__" = Kapalı
    std::wstring name;
};

inline constexpr wchar_t kAudioDisabledId[] = L"__DISABLED__";

struct RecordingConfig {
    CaptureSource source;
    uint32_t targetWidth = 0;   // 0 = Kaynak doğal çözünürlüğü
    uint32_t targetHeight = 0;  // 0 = Kaynak doğal çözünürlüğü
    uint32_t fps = 60;
    uint32_t bitrateKbps = 12000;
    EncoderMode encoderMode = EncoderMode::Auto;
    std::wstring loopbackDeviceId; // Boş = varsayılan sistem sesi, kAudioDisabledId = kapalı
    std::wstring micDeviceId;      // Boş = varsayılan mikrofon, kAudioDisabledId = kapalı
    float loopbackGain = 1.0f;     // Varsayılan %100
    float micGain = 2.0f;          // Varsayılan %200 (+6 dB)
    std::wstring webcamDeviceId = kWebcamDisabledId;
    WebcamPosition webcamPosition = WebcamPosition::BottomRight;
    WebcamSize webcamSize = WebcamSize::Medium;
    std::wstring outputFolder;
};

struct RecordingStats {
    bool recording = false;
    bool paused = false;
    double elapsedSeconds = 0.0;
    uint64_t encodedVideoFrames = 0;
    uint64_t droppedVideoFrames = 0;
    uint64_t approxFileBytes = 0;
    uint32_t bitrateKbps = 0;
    bool hasAudio = false;
    std::wstring encoderName;
    std::wstring outputFilePath;
    std::wstring audioWarning;
};

// Yüksek çözünürlüklü monotonic saat (100-nanosaniye Media Foundation birimleri)
class MasterClock {
public:
    MasterClock() {
        QueryPerformanceFrequency(&freq_);
    }

    int64_t NowHns() const noexcept {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const int64_t sec = now.QuadPart / freq_.QuadPart;
        const int64_t rem = now.QuadPart % freq_.QuadPart;
        return sec * 10'000'000LL + (rem * 10'000'000LL) / freq_.QuadPart;
    }

private:
    LARGE_INTEGER freq_{};
};

inline uint32_t MakeEven(uint32_t v) noexcept {
    v &= ~1u;
    return v < 16u ? 16u : v;
}

inline std::wstring FormatHrError(const wchar_t* context, HRESULT hr) {
    wchar_t buf[256]{};
    swprintf_s(buf, L"%s (HRESULT=0x%08X)", context, static_cast<unsigned>(hr));
    return buf;
}

std::vector<CaptureSource> EnumerateCaptureSources(HWND excludeSelf);

} // namespace kaptiv
