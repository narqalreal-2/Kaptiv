#pragma once

#include <windows.h>
#include <cstdint>
#include <functional>
#include <string>

namespace kaptiv {

struct UpdateCheckResult {
    bool success = false;
    bool updateAvailable = false;
    std::wstring latestTag;        // ör. L"v1.0.3"
    std::wstring releaseNotes;     // CRLF biçimli özet notlar
    std::wstring downloadUrl;      // kaptiv.exe indirme bağlantısı
    std::wstring errorMessage;
};

struct UpdateInstallResult {
    bool success = false;
    std::wstring errorMessage;
};

// Başlat Menüsü kısayolu (%APPDATA%\Microsoft\Windows\Start Menu\Programs\Kaptiv.lnk)
std::wstring GetStartMenuShortcutPath();
bool IsStartMenuShortcutCurrent();
HRESULT EnsureStartMenuShortcut(bool forceCreate, std::wstring& outError);

// GitHub Releases (narqalreal-2/Kaptiv) WinHTTP güncelleme denetimi
UpdateCheckResult CheckForUpdatesSync();

// Yeni kaptiv.exe dosyasını indirir, PE başlığını doğrular ve kendi kendini güncelleyen yardımcı betiği başlatır
UpdateInstallResult DownloadAndLaunchUpdate(
    const std::wstring& downloadUrl,
    std::function<void(uint64_t downloadedBytes, uint64_t totalBytes)> onProgress);

} // namespace kaptiv
