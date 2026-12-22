#include "settings.hpp"
#include "common.hpp"

#include <shlobj.h>
#include <knownfolders.h>
#include <cwchar>
#include <iterator>

namespace kaptiv {

namespace {

constexpr wchar_t kSecGeneral[] = L"General";
constexpr wchar_t kSecVideo[]   = L"Video";
constexpr wchar_t kSecAudio[]   = L"Audio";
constexpr wchar_t kSecWebcam[]  = L"Webcam";
constexpr wchar_t kSecWindow[]  = L"Window";

std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, len);
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

bool IsDirectoryWritable(const std::wstring& dir) {
    const std::wstring probe = dir + L"\\.kaptiv_ini_probe.tmp";
    HANDLE h = CreateFileW(
        probe.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
}

void WriteIniInt(const wchar_t* section, const wchar_t* key, int value, const std::wstring& iniPath) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"%d", value);
    WritePrivateProfileStringW(section, key, buf, iniPath.c_str());
}

std::wstring ReadIniString(
    const wchar_t* section, const wchar_t* key, const wchar_t* defaultVal, const std::wstring& iniPath)
{
    wchar_t buf[1024]{};
    GetPrivateProfileStringW(
        section, key, defaultVal, buf, static_cast<DWORD>(std::size(buf)), iniPath.c_str());
    return buf;
}

} // namespace

std::wstring ResolveSettingsIniPath() {
    static std::wstring cachedPath;
    if (!cachedPath.empty()) {
        return cachedPath;
    }

    const std::wstring exeDir = GetExeDirectory();
    if (IsDirectoryWritable(exeDir)) {
        cachedPath = exeDir + L"\\kaptiv.ini";
        return cachedPath;
    }

    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        std::wstring dir = std::wstring(appData) + L"\\Kaptiv";
        CoTaskMemFree(appData);
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        cachedPath = dir + L"\\kaptiv.ini";
        return cachedPath;
    }

    cachedPath = exeDir + L"\\kaptiv.ini";
    return cachedPath;
}

AppSettings LoadSettings(const std::wstring& defaultOutputFolder) {
    AppSettings s{};
    s.outputFolder = defaultOutputFolder;

    const std::wstring iniPath = ResolveSettingsIniPath();
    if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return s;
    }

    s.outputFolder = ReadIniString(kSecGeneral, L"OutputFolder", defaultOutputFolder.c_str(), iniPath);
    if (s.outputFolder.empty()) {
        s.outputFolder = defaultOutputFolder;
    }
    s.autoStartMenuShortcut = GetPrivateProfileIntW(kSecGeneral, L"AutoStartMenuShortcut", 1, iniPath.c_str()) != 0;

    s.sourceType = static_cast<int>(GetPrivateProfileIntW(kSecVideo, L"SourceType", 0, iniPath.c_str()));
    s.resolutionIndex = static_cast<int>(GetPrivateProfileIntW(kSecVideo, L"ResolutionIndex", 0, iniPath.c_str()));
    s.fpsIndex = static_cast<int>(GetPrivateProfileIntW(kSecVideo, L"FpsIndex", 0, iniPath.c_str()));
    s.bitrateIndex = static_cast<int>(GetPrivateProfileIntW(kSecVideo, L"BitrateIndex", 0, iniPath.c_str()));
    s.encoderIndex = static_cast<int>(GetPrivateProfileIntW(kSecVideo, L"EncoderIndex", 0, iniPath.c_str()));

    s.loopbackDeviceId = ReadIniString(kSecAudio, L"LoopbackDeviceId", L"", iniPath);
    s.micDeviceId = ReadIniString(kSecAudio, L"MicDeviceId", kAudioDisabledId, iniPath);
    s.sysGainIndex = static_cast<int>(GetPrivateProfileIntW(kSecAudio, L"SysGainIndex", 2, iniPath.c_str()));
    s.micGainIndex = static_cast<int>(GetPrivateProfileIntW(kSecAudio, L"MicGainIndex", 3, iniPath.c_str()));

    s.webcamDeviceIndex = static_cast<int>(GetPrivateProfileIntW(kSecWebcam, L"DeviceIndex", 0, iniPath.c_str()));
    s.webcamDeviceId = ReadIniString(kSecWebcam, L"DeviceId", kWebcamDisabledId, iniPath);
    s.webcamPosition = static_cast<int>(GetPrivateProfileIntW(kSecWebcam, L"Position", 0, iniPath.c_str()));
    s.webcamSize = static_cast<int>(GetPrivateProfileIntW(kSecWebcam, L"Size", 1, iniPath.c_str()));

    const int hasPos = static_cast<int>(GetPrivateProfileIntW(kSecWindow, L"HasPosition", 0, iniPath.c_str()));
    if (hasPos != 0) {
        s.windowX = static_cast<int>(GetPrivateProfileIntW(kSecWindow, L"X", CW_USEDEFAULT, iniPath.c_str()));
        s.windowY = static_cast<int>(GetPrivateProfileIntW(kSecWindow, L"Y", CW_USEDEFAULT, iniPath.c_str()));
    }

    return s;
}

bool SaveSettings(const AppSettings& s) {
    const std::wstring iniPath = ResolveSettingsIniPath();
    if (iniPath.empty()) return false;

    const BOOL ok = WritePrivateProfileStringW(kSecGeneral, L"OutputFolder", s.outputFolder.c_str(), iniPath.c_str());
    WriteIniInt(kSecGeneral, L"AutoStartMenuShortcut", s.autoStartMenuShortcut ? 1 : 0, iniPath);

    WriteIniInt(kSecVideo, L"SourceType", s.sourceType, iniPath);
    WriteIniInt(kSecVideo, L"ResolutionIndex", s.resolutionIndex, iniPath);
    WriteIniInt(kSecVideo, L"FpsIndex", s.fpsIndex, iniPath);
    WriteIniInt(kSecVideo, L"BitrateIndex", s.bitrateIndex, iniPath);
    WriteIniInt(kSecVideo, L"EncoderIndex", s.encoderIndex, iniPath);

    WritePrivateProfileStringW(kSecAudio, L"LoopbackDeviceId", s.loopbackDeviceId.c_str(), iniPath.c_str());
    WritePrivateProfileStringW(kSecAudio, L"MicDeviceId", s.micDeviceId.c_str(), iniPath.c_str());
    WriteIniInt(kSecAudio, L"SysGainIndex", s.sysGainIndex, iniPath);
    WriteIniInt(kSecAudio, L"MicGainIndex", s.micGainIndex, iniPath);

    WriteIniInt(kSecWebcam, L"DeviceIndex", s.webcamDeviceIndex, iniPath);
    WritePrivateProfileStringW(kSecWebcam, L"DeviceId", s.webcamDeviceId.c_str(), iniPath.c_str());
    WriteIniInt(kSecWebcam, L"Position", s.webcamPosition, iniPath);
    WriteIniInt(kSecWebcam, L"Size", s.webcamSize, iniPath);

    if (s.windowX != CW_USEDEFAULT && s.windowY != CW_USEDEFAULT) {
        WriteIniInt(kSecWindow, L"HasPosition", 1, iniPath);
        WriteIniInt(kSecWindow, L"X", s.windowX, iniPath);
        WriteIniInt(kSecWindow, L"Y", s.windowY, iniPath);
    }

    return ok != FALSE;
}

} // namespace kaptiv
