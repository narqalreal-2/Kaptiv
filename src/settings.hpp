#pragma once

#include <windows.h>
#include <string>

namespace kaptiv {

struct AppSettings {
    std::wstring outputFolder;
    int sourceType = 0;               // 0 = Monitor (Tüm Ekran), 1 = Window (Pencere)
    int resolutionIndex = 0;          // 0 = Doğal, 1 = 1080p, 2 = 720p, 3 = 1440p
    int fpsIndex = 0;                 // 0 = 60, 1 = 120, 2 = 30
    int bitrateIndex = 0;             // 0 = 12, 1 = 20, 2 = 35, 3 = 50, 4 = 6 Mbps
    int encoderIndex = 0;             // 0 = Otomatik (NVENC), 1 = Yazılım (Microsoft H.264)
    std::wstring loopbackDeviceId;    // "" = Varsayılan, "__DISABLED__" = Kapalı, veya cihaz ID
    std::wstring micDeviceId = L"__DISABLED__";
    int sysGainIndex = 2;             // %100
    int micGainIndex = 3;             // %200 (+6 dB)
    int webcamDeviceIndex = 0;        // 0 = Kapalı, 1..N = kamera indeksi
    std::wstring webcamDeviceId = L"__DISABLED__";
    int webcamPosition = 0;           // 0 = Sağ Alt, 1 = Sol Alt, 2 = Sağ Üst, 3 = Sol Üst
    int webcamSize = 1;               // 0 = Küçük, 1 = Orta, 2 = Büyük
    bool autoStartMenuShortcut = true;
    int windowX = CW_USEDEFAULT;
    int windowY = CW_USEDEFAULT;
};

// Önce kaptiv.exe klasöründe kaptiv.ini kullanır; yazılabilir değilse %APPDATA%\Kaptiv\kaptiv.ini'ye geçer
std::wstring ResolveSettingsIniPath();
AppSettings LoadSettings(const std::wstring& defaultOutputFolder);
bool SaveSettings(const AppSettings& settings);

} // namespace kaptiv
