#include "version.hpp"
#include "common.hpp"
#include "settings.hpp"
#include "screenshot.hpp"
#include "audio_pipeline.hpp"
#include "webcam_pipeline.hpp"
#include "recorder.hpp"
#include "updater.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <objidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
namespace Gdiplus {
    using std::min;
    using std::max;
}
#pragma warning(push)
#pragma warning(disable : 4458)
#include <gdiplus.h>
#pragma warning(pop)

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/base.h>

#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace kaptiv;

namespace {

constexpr wchar_t kWindowClassName[] = L"KaptivMainWindowClass";
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_CAPTURE_CLOSED = WM_APP + 2;
constexpr UINT WM_APP_STOP_FINISHED = WM_APP + 3;
constexpr UINT WM_APP_AUDIO_WARNING = WM_APP + 4;
constexpr UINT WM_APP_UPDATE_CHECK_DONE = WM_APP + 5;
constexpr UINT WM_APP_UPDATE_PROGRESS = WM_APP + 6;
constexpr UINT WM_APP_UPDATE_INSTALL_DONE = WM_APP + 7;

constexpr UINT ID_TRAY_ICON = 1;
constexpr UINT ID_TIMER_UI = 10;
constexpr UINT ID_TIMER_VU = 11;
constexpr UINT ID_TIMER_STOP_WATCHDOG = 12;

constexpr int ID_HOTKEY_TOGGLE_REC = 100;
constexpr int ID_HOTKEY_TOGGLE_PAUSE = 101;
constexpr int ID_HOTKEY_SCREENSHOT = 102;

// Sekme Butonları
constexpr int IDC_TAB_RECORD = 190;
constexpr int IDC_TAB_UPDATES = 191;

// Kayıt Sekmesi Kontrolleri
constexpr int IDC_COMBO_SOURCE = 201;
constexpr int IDC_BTN_REFRESH = 202;
constexpr int IDC_COMBO_RES = 203;
constexpr int IDC_COMBO_FPS = 204;
constexpr int IDC_COMBO_BITRATE = 205;
constexpr int IDC_COMBO_LOOPBACK = 206;
constexpr int IDC_COMBO_SYS_GAIN = 207;
constexpr int IDC_VU_LOOPBACK = 208;
constexpr int IDC_COMBO_MIC = 209;
constexpr int IDC_COMBO_MIC_GAIN = 210;
constexpr int IDC_VU_MIC = 211;
constexpr int IDC_EDIT_FOLDER = 212;
constexpr int IDC_BTN_BROWSE = 213;
constexpr int IDC_BTN_OPEN_FOLDER = 214;
constexpr int IDC_BTN_START_STOP = 215;
constexpr int IDC_BTN_PAUSE = 216;
constexpr int IDC_BTN_SCREENSHOT = 217;
constexpr int IDC_BTN_TRAY = 218;
constexpr int IDC_COMBO_ENCODER = 219;
constexpr int IDC_COMBO_WEBCAM = 220;
constexpr int IDC_COMBO_WEBCAM_POS = 221;
constexpr int IDC_COMBO_WEBCAM_SIZE = 222;

// Güncellemeler Sekmesi Kontrolleri
constexpr int IDC_EDIT_RELEASE_NOTES = 240;
constexpr int IDC_BTN_CHECK_UPDATE = 241;
constexpr int IDC_BTN_INSTALL_UPDATE = 242;
constexpr int IDC_BTN_ADD_STARTMENU = 243;

constexpr UINT IDM_TRAY_SHOW = 301;
constexpr UINT IDM_TRAY_REC = 302;
constexpr UINT IDM_TRAY_PAUSE = 303;
constexpr UINT IDM_TRAY_SCREENSHOT = 304;
constexpr UINT IDM_TRAY_OPEN_FOLDER = 305;
constexpr UINT IDM_TRAY_EXIT = 306;

// Koyu Tema Renk Paleti
constexpr COLORREF kColWindowBg      = RGB(20, 22, 26);    // #14161A
constexpr COLORREF kColCardBg        = RGB(29, 32, 38);    // #1D2026
constexpr COLORREF kColCardBorder    = RGB(42, 47, 58);    // #2A2F3A
constexpr COLORREF kColInputBg       = RGB(26, 29, 36);    // #1A1D24
constexpr COLORREF kColInputHover    = RGB(34, 38, 48);    // #222630
constexpr COLORREF kColInputDisabled = RGB(22, 25, 32);    // #161920
constexpr COLORREF kColInputBorder   = RGB(46, 52, 64);    // #2E3440
constexpr COLORREF kColInputFocus    = RGB(59, 130, 246);  // #3B82F6
constexpr COLORREF kColListSelect    = RGB(37, 99, 235);   // #2563EB
constexpr COLORREF kColTextPrimary   = RGB(230, 232, 236); // #E6E8EC
constexpr COLORREF kColTextSecondary = RGB(156, 163, 175); // #9CA3AF
constexpr COLORREF kColTextMuted     = RGB(111, 119, 135); // #6F7787
constexpr COLORREF kColTextWarning   = RGB(251, 191, 36);  // #FBBF24
constexpr COLORREF kColTextGreen     = RGB(74, 222, 128);  // #4ADE80
constexpr COLORREF kColTextBlue      = RGB(96, 165, 250);  // #60A5FA

// Sabit mantıksal pencere boyutları (96 DPI)
constexpr int kWinW = 564;
constexpr int kWinH = 612;

enum class ActiveTab {
    Record,
    Updates
};

struct ResolutionOption {
    const wchar_t* label;
    uint32_t width;
    uint32_t height;
};

constexpr ResolutionOption kResolutions[] = {
    { L"Doğal (Kaynak)", 0, 0 },
    { L"1920 x 1080 (1080p)", 1920, 1080 },
    { L"1280 x 720 (720p)", 1280, 720 },
    { L"2560 x 1440 (1440p)", 2560, 1440 }
};

struct GainOption {
    const wchar_t* label;
    float multiplier;
};

constexpr GainOption kSysGainOptions[] = {
    { L"%50",  0.50f },
    { L"%75",  0.75f },
    { L"%100", 1.00f },
    { L"%125", 1.25f },
    { L"%150", 1.50f },
    { L"%200", 2.00f }
};
constexpr int kDefaultSysGainIdx = 2; // %100

constexpr GainOption kMicGainOptions[] = {
    { L"%50",       0.50f },
    { L"%100",      1.00f },
    { L"%150",      1.50f },
    { L"%200 (+6)", 2.00f },
    { L"%250",      2.50f },
    { L"%300",      3.00f }
};
constexpr int kDefaultMicGainIdx = 3; // %200 (+6 dB)

constexpr uint32_t kFpsOptions[] = { 60, 120, 30 };
constexpr uint32_t kBitrateKbpsOptions[] = { 12000, 20000, 35000, 50000, 6000 };
constexpr const wchar_t* kEncoderOptions[] = {
    L"Otomatik (NVENC)",
    L"Yazılım (Microsoft H.264)"
};

constexpr const wchar_t* kWebcamPosOptions[] = {
    L"Sağ Alt",
    L"Sol Alt",
    L"Sağ Üst",
    L"Sol Üst"
};

constexpr const wchar_t* kWebcamSizeOptions[] = {
    L"Küçük (%15)",
    L"Orta (%20)",
    L"Büyük (%25)"
};

struct ButtonVisualState {
    bool hovered = false;
    bool tracking = false;
};

struct VuMeterState {
    float level = 0.0f;
    float peakHold = 0.0f;
    int holdTicks = 0;

    bool Step(float target) noexcept {
        const float prevLevel = level;
        const float prevPeak = peakHold;

        if (target >= level) {
            level = target;
        } else {
            level = std::max(0.0f, level - 0.042f);
            if (level < target) level = target;
        }

        if (level >= peakHold) {
            peakHold = level;
            holdTicks = 10;
        } else if (holdTicks > 0) {
            --holdTicks;
        } else {
            peakHold = std::max(level, peakHold - 0.022f);
        }

        return (std::fabs(level - prevLevel) > 0.002f) || (std::fabs(peakHold - prevPeak) > 0.002f);
    }

    void Reset() noexcept {
        level = 0.0f;
        peakHold = 0.0f;
        holdTicks = 0;
    }
};

struct AppState {
    HWND hwnd = nullptr;
    UINT dpi = 96;
    ActiveTab activeTab = ActiveTab::Record;

    HFONT fontRegular = nullptr;
    HFONT fontSemiBold = nullptr;
    HFONT fontTitle = nullptr;
    HFONT fontSection = nullptr;
    HFONT fontSmall = nullptr;

    HBRUSH brushWindowBg = nullptr;
    HBRUSH brushCardBg = nullptr;
    HBRUSH brushInputBg = nullptr;
    HICON trayIcon = nullptr;

    NOTIFYICONDATAW nid{};

    // Sekmeler
    HWND btnTabRecord = nullptr;
    HWND btnTabUpdates = nullptr;

    // Kayıt sekmesi kontrolleri
    std::vector<HWND> recordControls;
    HWND cbSource = nullptr;
    HWND btnRefresh = nullptr;
    HWND cbRes = nullptr;
    HWND cbFps = nullptr;
    HWND cbBitrate = nullptr;
    HWND cbEncoder = nullptr;
    HWND cbWebcam = nullptr;
    HWND cbWebcamPos = nullptr;
    HWND cbWebcamSize = nullptr;
    HWND cbLoopback = nullptr;
    HWND cbSysGain = nullptr;
    HWND vuLoopback = nullptr;
    HWND cbMic = nullptr;
    HWND cbMicGain = nullptr;
    HWND vuMic = nullptr;
    HWND editFolder = nullptr;
    HWND btnBrowse = nullptr;
    HWND btnOpenFolder = nullptr;
    HWND btnStartStop = nullptr;
    HWND btnPause = nullptr;
    HWND btnScreenshot = nullptr;
    HWND btnTray = nullptr;

    // Güncellemeler sekmesi kontrolleri
    std::vector<HWND> updateControls;
    HWND editReleaseNotes = nullptr;
    HWND btnCheckUpdate = nullptr;
    HWND btnInstallUpdate = nullptr;
    HWND btnAddStartMenu = nullptr;

    // Geometri dikdörtgenleri
    RECT rcCardVideo{};
    RECT rcCardAudio{};
    RECT rcFolderBox{};
    RECT rcCardUpdate{};
    RECT rcNotesBox{};
    RECT rcCardShortcut{};
    RECT rcStatusCard{};

    std::unordered_map<HWND, ButtonVisualState> buttonStates;
    std::unordered_map<HWND, ButtonVisualState> comboStates;
    VuMeterState vuSysState{};
    VuMeterState vuMicState{};

    std::vector<CaptureSource> sources;
    std::vector<WebcamDeviceInfo> webcamDevices;
    std::vector<AudioDeviceInfo> loopbackDevices;
    std::vector<AudioDeviceInfo> micDevices;
    std::wstring outputFolder;
    std::wstring lastMessage;
    std::wstring pendingStopMessage;
    std::wstring audioWarning;
    std::wstring screenshotNotice;
    ULONGLONG screenshotNoticeUntil = 0;
    AppSettings settings{};
    bool uiReady = false;

    // Güncelleme & Başlat Menüsü durumu
    bool updateBusy = false;
    bool updateAvailable = false;
    std::wstring updateLatestTag;
    std::wstring updateDownloadUrl;
    std::wstring updateStatusText = L"GitHub Releases üzerinden yeni sürümleri kontrol edebilirsiniz.";
    COLORREF updateStatusColor = kColTextSecondary;
    bool startMenuRegistered = false;
    std::wstring startMenuStatusText;
    std::thread updateThread;

    bool pulseOn = true;
    std::unique_ptr<Recorder> recorder;
    std::unique_ptr<AudioMonitor> audioMonitor;
};

int Scale(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

std::wstring FormatFileSize(uint64_t bytes) {
    wchar_t buf[64]{};
    const double kb = static_cast<double>(bytes) / 1024.0;
    const double mb = kb / 1024.0;
    const double gb = mb / 1024.0;
    if (gb >= 1.0) {
        swprintf_s(buf, L"%.2f GB", gb);
    } else if (mb >= 1.0) {
        swprintf_s(buf, L"%.1f MB", mb);
    } else {
        swprintf_s(buf, L"%.0f KB", kb);
    }
    return buf;
}

float GetSelectedSysGain(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbSysGain, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && static_cast<size_t>(idx) < std::size(kSysGainOptions)) {
        return kSysGainOptions[idx].multiplier;
    }
    return 1.0f;
}

float GetSelectedMicGain(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbMicGain, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && static_cast<size_t>(idx) < std::size(kMicGainOptions)) {
        return kMicGainOptions[idx].multiplier;
    }
    return 2.0f;
}

std::wstring GetSelectedLoopbackId(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbLoopback, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && static_cast<size_t>(idx) < app.loopbackDevices.size()) {
        return app.loopbackDevices[static_cast<size_t>(idx)].id;
    }
    return L"";
}

std::wstring GetSelectedMicId(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbMic, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && static_cast<size_t>(idx) < app.micDevices.size()) {
        return app.micDevices[static_cast<size_t>(idx)].id;
    }
    return kAudioDisabledId;
}

EncoderMode GetSelectedEncoderMode(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbEncoder, CB_GETCURSEL, 0, 0);
    return (idx == 1) ? EncoderMode::Software : EncoderMode::Auto;
}

std::wstring GetSelectedWebcamId(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbWebcam, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && static_cast<size_t>(idx) < app.webcamDevices.size()) {
        return app.webcamDevices[static_cast<size_t>(idx)].id;
    }
    return kWebcamDisabledId;
}

WebcamPosition GetSelectedWebcamPosition(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbWebcamPos, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && idx <= 3) {
        return static_cast<WebcamPosition>(idx);
    }
    return WebcamPosition::BottomRight;
}

WebcamSize GetSelectedWebcamSize(const AppState& app) {
    const LRESULT idx = SendMessageW(app.cbWebcamSize, CB_GETCURSEL, 0, 0);
    if (idx >= 0 && idx <= 2) {
        return static_cast<WebcamSize>(idx);
    }
    return WebcamSize::Medium;
}

void RestartAudioPreview(AppState& app) {
    if (!app.audioMonitor || !app.recorder) return;
    if (app.recorder->IsRecording() || app.recorder->IsStopping() || !IsWindowVisible(app.hwnd)) {
        app.audioMonitor->Stop();
        return;
    }
    app.audioMonitor->Start(
        GetSelectedLoopbackId(app),
        GetSelectedMicId(app),
        GetSelectedSysGain(app),
        GetSelectedMicGain(app));
}

void ApplyLiveAudioGains(AppState& app) {
    const float sysGain = GetSelectedSysGain(app);
    const float micGain = GetSelectedMicGain(app);
    if (app.recorder) {
        app.recorder->SetAudioGains(sysGain, micGain);
    }
    if (app.audioMonitor) {
        app.audioMonitor->SetGains(sysGain, micGain);
    }
}

void RefreshStartMenuStatus(AppState& app) {
    app.startMenuRegistered = IsStartMenuShortcutCurrent();
    if (app.startMenuRegistered) {
        app.startMenuStatusText = L"✓ Başlat Menüsünde kayıtlı (Kaptiv.lnk bu dosyayı gösteriyor)";
    } else {
        app.startMenuStatusText = L"Başlat Menüsü kısayolu güncel değil veya bulunamadı.";
    }
}

void SelectComboByDeviceId(HWND cb, const std::vector<AudioDeviceInfo>& list, const std::wstring& targetId) {
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].id == targetId) {
            SendMessageW(cb, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
            return;
        }
    }
}

void ApplyLoadedSettingsToUi(AppState& app) {
    const auto& s = app.settings;
    if (s.resolutionIndex >= 0 && static_cast<size_t>(s.resolutionIndex) < std::size(kResolutions)) {
        SendMessageW(app.cbRes, CB_SETCURSEL, static_cast<WPARAM>(s.resolutionIndex), 0);
    }
    if (s.fpsIndex >= 0 && static_cast<size_t>(s.fpsIndex) < std::size(kFpsOptions)) {
        SendMessageW(app.cbFps, CB_SETCURSEL, static_cast<WPARAM>(s.fpsIndex), 0);
    }
    if (s.bitrateIndex >= 0 && static_cast<size_t>(s.bitrateIndex) < std::size(kBitrateKbpsOptions)) {
        SendMessageW(app.cbBitrate, CB_SETCURSEL, static_cast<WPARAM>(s.bitrateIndex), 0);
    }
    if (s.encoderIndex >= 0 && static_cast<size_t>(s.encoderIndex) < std::size(kEncoderOptions)) {
        SendMessageW(app.cbEncoder, CB_SETCURSEL, static_cast<WPARAM>(s.encoderIndex), 0);
    }
    if (app.recorder) {
        app.recorder->SetPreferredEncoderMode(GetSelectedEncoderMode(app));
    }
    if (s.webcamPosition >= 0 && static_cast<size_t>(s.webcamPosition) < std::size(kWebcamPosOptions)) {
        SendMessageW(app.cbWebcamPos, CB_SETCURSEL, static_cast<WPARAM>(s.webcamPosition), 0);
    }
    if (s.webcamSize >= 0 && static_cast<size_t>(s.webcamSize) < std::size(kWebcamSizeOptions)) {
        SendMessageW(app.cbWebcamSize, CB_SETCURSEL, static_cast<WPARAM>(s.webcamSize), 0);
    }
    bool camMatched = false;
    if (!s.webcamDeviceId.empty() && s.webcamDeviceId != kWebcamDisabledId) {
        for (size_t i = 0; i < app.webcamDevices.size(); ++i) {
            if (app.webcamDevices[i].id == s.webcamDeviceId) {
                SendMessageW(app.cbWebcam, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
                camMatched = true;
                break;
            }
        }
    }
    if (!camMatched && s.webcamDeviceIndex >= 0 && static_cast<size_t>(s.webcamDeviceIndex) < app.webcamDevices.size()) {
        SendMessageW(app.cbWebcam, CB_SETCURSEL, static_cast<WPARAM>(s.webcamDeviceIndex), 0);
    }
    if (s.sysGainIndex >= 0 && static_cast<size_t>(s.sysGainIndex) < std::size(kSysGainOptions)) {
        SendMessageW(app.cbSysGain, CB_SETCURSEL, static_cast<WPARAM>(s.sysGainIndex), 0);
    }
    if (s.micGainIndex >= 0 && static_cast<size_t>(s.micGainIndex) < std::size(kMicGainOptions)) {
        SendMessageW(app.cbMicGain, CB_SETCURSEL, static_cast<WPARAM>(s.micGainIndex), 0);
    }

    SelectComboByDeviceId(app.cbLoopback, app.loopbackDevices, s.loopbackDeviceId);
    SelectComboByDeviceId(app.cbMic, app.micDevices, s.micDeviceId);

    const CaptureSourceType wantType = (s.sourceType == 1) ? CaptureSourceType::Window : CaptureSourceType::Monitor;
    for (size_t i = 0; i < app.sources.size(); ++i) {
        if (app.sources[i].type == wantType) {
            SendMessageW(app.cbSource, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
            break;
        }
    }
}

void PersistCurrentSettings(AppState& app) {
    if (!app.uiReady) return;

    app.settings.outputFolder = app.outputFolder;
    app.settings.resolutionIndex = static_cast<int>(SendMessageW(app.cbRes, CB_GETCURSEL, 0, 0));
    app.settings.fpsIndex = static_cast<int>(SendMessageW(app.cbFps, CB_GETCURSEL, 0, 0));
    app.settings.bitrateIndex = static_cast<int>(SendMessageW(app.cbBitrate, CB_GETCURSEL, 0, 0));
    app.settings.encoderIndex = static_cast<int>(SendMessageW(app.cbEncoder, CB_GETCURSEL, 0, 0));
    app.settings.webcamDeviceIndex = static_cast<int>(SendMessageW(app.cbWebcam, CB_GETCURSEL, 0, 0));
    app.settings.webcamDeviceId = GetSelectedWebcamId(app);
    app.settings.webcamPosition = static_cast<int>(SendMessageW(app.cbWebcamPos, CB_GETCURSEL, 0, 0));
    app.settings.webcamSize = static_cast<int>(SendMessageW(app.cbWebcamSize, CB_GETCURSEL, 0, 0));
    app.settings.loopbackDeviceId = GetSelectedLoopbackId(app);
    app.settings.micDeviceId = GetSelectedMicId(app);
    app.settings.sysGainIndex = static_cast<int>(SendMessageW(app.cbSysGain, CB_GETCURSEL, 0, 0));
    app.settings.micGainIndex = static_cast<int>(SendMessageW(app.cbMicGain, CB_GETCURSEL, 0, 0));

    const LRESULT srcIdx = SendMessageW(app.cbSource, CB_GETCURSEL, 0, 0);
    if (srcIdx >= 0 && static_cast<size_t>(srcIdx) < app.sources.size()) {
        app.settings.sourceType = (app.sources[static_cast<size_t>(srcIdx)].type == CaptureSourceType::Window) ? 1 : 0;
    }

    if (app.hwnd && !IsIconic(app.hwnd) && IsWindowVisible(app.hwnd)) {
        RECT wr{};
        if (GetWindowRect(app.hwnd, &wr)) {
            app.settings.windowX = wr.left;
            app.settings.windowY = wr.top;
        }
    }

    SaveSettings(app.settings);
}

void TakeScreenshot(AppState& app) {
    CaptureSource src{};
    const LRESULT srcIdx = SendMessageW(app.cbSource, CB_GETCURSEL, 0, 0);
    if (srcIdx >= 0 && static_cast<size_t>(srcIdx) < app.sources.size()) {
        src = app.sources[static_cast<size_t>(srcIdx)];
    }

    const ScreenshotResult res = CaptureScreenshotPng(src, app.outputFolder, app.hwnd);
    if (res.success) {
        if (res.copiedToClipboard) {
            app.screenshotNotice = L"Ekran görüntüsü kaydedildi ve panoya kopyalandı: " + res.fileName;
        } else {
            app.screenshotNotice = L"Ekran görüntüsü kaydedildi: " + res.fileName;
        }
        app.screenshotNoticeUntil = GetTickCount64() + 5500;
        app.lastMessage = app.screenshotNotice;
        InvalidateRect(app.hwnd, &app.rcStatusCard, FALSE);
    } else {
        MessageBoxW(app.hwnd, res.errorMessage.c_str(), L"Kaptiv — Ekran Görüntüsü Hatası", MB_ICONERROR);
    }
}

void SwitchTab(AppState& app, ActiveTab tab) {
    app.activeTab = tab;
    const int showRec = (tab == ActiveTab::Record) ? SW_SHOW : SW_HIDE;
    const int showUpd = (tab == ActiveTab::Updates) ? SW_SHOW : SW_HIDE;

    for (HWND c : app.recordControls) {
        ShowWindow(c, showRec);
    }
    for (HWND c : app.updateControls) {
        ShowWindow(c, showUpd);
    }

    if (tab == ActiveTab::Updates) {
        RefreshStartMenuStatus(app);
    }

    InvalidateRect(app.btnTabRecord, nullptr, FALSE);
    InvalidateRect(app.btnTabUpdates, nullptr, FALSE);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

Gdiplus::Color ToGdip(COLORREF c, BYTE alpha = 255) noexcept {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void AddRoundRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    const float d = std::min(r * 2.0f, std::min(w, h));
    if (d <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillAndStrokeRoundRect(
    Gdiplus::Graphics& g,
    const RECT& rc,
    float radius,
    Gdiplus::Color fillColor,
    Gdiplus::Color borderColor,
    float borderWidth = 1.0f)
{
    const float x = static_cast<float>(rc.left);
    const float y = static_cast<float>(rc.top);
    const float w = static_cast<float>(rc.right - rc.left) - 1.0f;
    const float h = static_cast<float>(rc.bottom - rc.top) - 1.0f;
    if (w <= 0.0f || h <= 0.0f) return;

    Gdiplus::GraphicsPath path;
    AddRoundRectPath(path, x, y, w, h, radius);

    Gdiplus::SolidBrush brush(fillColor);
    g.FillPath(&brush, &path);

    if (borderColor.GetAlpha() > 0 && borderWidth > 0.0f) {
        Gdiplus::Pen pen(borderColor, borderWidth);
        g.DrawPath(&pen, &path);
    }
}

void EnableDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    constexpr DWORD kDwmwaDarkMode = 20;
    constexpr DWORD kDwmwaDarkModeLegacy = 19;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, kDwmwaDarkModeLegacy, &dark, sizeof(dark));
    }
}

void ApplyDarkComboTheme(HWND cb) {
    SetWindowTheme(cb, L"", L"");
    COMBOBOXINFO cbi{};
    cbi.cbSize = sizeof(cbi);
    if (GetComboBoxInfo(cb, &cbi) && cbi.hwndList) {
        SetWindowTheme(cbi.hwndList, L"DarkMode_Explorer", nullptr);
    }
}

std::wstring GetComboItemText(HWND cb, int index) {
    if (index < 0) return {};
    const LRESULT len = SendMessageW(cb, CB_GETLBTEXTLEN, static_cast<WPARAM>(index), 0);
    if (len <= 0 || len == CB_ERR) return {};
    std::wstring text(static_cast<size_t>(len), L'\0');
    SendMessageW(cb, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(text.data()));
    return text;
}

void PaintModernComboBox(AppState& app, HWND cb, HDC hdc) {
    RECT rc{};
    GetClientRect(cb, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    const bool disabled = !IsWindowEnabled(cb);
    const bool focused = (GetFocus() == cb) && !disabled;
    const bool dropped = (SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0) != FALSE) && !disabled;
    const bool hovered = app.comboStates[cb].hovered && !disabled;

    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    const RECT localRc{ 0, 0, w, h };
    FillRect(memDC, &localRc, app.brushCardBg);

    Gdiplus::Graphics g(memDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    COLORREF fillCol = kColInputBg;
    COLORREF borderCol = kColInputBorder;
    float borderW = 1.0f;

    if (disabled) {
        fillCol = kColInputDisabled;
        borderCol = RGB(38, 43, 53);
    } else if (dropped || focused) {
        fillCol = dropped ? kColInputHover : kColInputBg;
        borderCol = kColInputFocus;
        borderW = 1.25f;
    } else if (hovered) {
        fillCol = kColInputHover;
        borderCol = RGB(66, 75, 92);
    }

    const float radius = static_cast<float>(S(8));
    FillAndStrokeRoundRect(g, localRc, radius, ToGdip(fillCol), ToGdip(borderCol), borderW);

    // Seçili metin
    const int curSel = static_cast<int>(SendMessageW(cb, CB_GETCURSEL, 0, 0));
    const std::wstring text = GetComboItemText(cb, curSel);
    if (!text.empty()) {
        SetBkMode(memDC, TRANSPARENT);
        SetTextColor(memDC, disabled ? kColTextMuted : kColTextPrimary);
        HGDIOBJ oldFont = SelectObject(memDC, app.fontRegular);
        RECT textRc{ S(10), 0, std::max(S(12), w - S(26)), h };
        DrawTextW(memDC, text.c_str(), -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(memDC, oldFont);
    }

    // Sağ tarafta keskin ve sade aşağı/yukarı ok (chevron)
    const float cx = static_cast<float>(w - S(14));
    const float cy = static_cast<float>(h) * 0.5f;
    const float aw = static_cast<float>(S(4));
    const float ah = static_cast<float>(S(2)) + 0.3f;

    COLORREF arrowCol = disabled ? RGB(84, 92, 108)
        : (dropped || focused ? kColInputFocus : (hovered ? kColTextPrimary : kColTextSecondary));
    Gdiplus::Pen arrowPen(ToGdip(arrowCol), 1.6f);
    arrowPen.SetStartCap(Gdiplus::LineCapRound);
    arrowPen.SetEndCap(Gdiplus::LineCapRound);
    arrowPen.SetLineJoin(Gdiplus::LineJoinRound);

    Gdiplus::PointF pts[3];
    if (dropped) {
        pts[0] = { cx - aw, cy + ah * 0.7f };
        pts[1] = { cx,      cy - ah * 0.9f };
        pts[2] = { cx + aw, cy + ah * 0.7f };
    } else {
        pts[0] = { cx - aw, cy - ah * 0.7f };
        pts[1] = { cx,      cy + ah * 0.9f };
        pts[2] = { cx + aw, cy - ah * 0.7f };
    }
    g.DrawLines(&arrowPen, pts, 3);

    BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

void DrawModernComboItem(AppState& app, const DRAWITEMSTRUCT* dis) {
    if (!dis) return;
    if ((dis->itemState & ODS_COMBOBOXEDIT) != 0) {
        InvalidateRect(dis->hwndItem, nullptr, FALSE);
        return;
    }

    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    HDC memDC = CreateCompatibleDC(dis->hDC);
    HBITMAP memBmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    const RECT localRc{ 0, 0, w, h };
    FillRect(memDC, &localRc, app.brushInputBg);

    const bool selected = (dis->itemState & ODS_SELECTED) != 0;
    if (selected) {
        Gdiplus::Graphics g(memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        RECT pillRc{ S(3), S(1), std::max(S(4), w - S(3)), std::max(S(2), h - S(1)) };
        FillAndStrokeRoundRect(g, pillRc, static_cast<float>(S(5)),
            ToGdip(kColListSelect), Gdiplus::Color(0, 0, 0, 0), 0.0f);
    }

    if (dis->itemID != static_cast<UINT>(-1)) {
        const std::wstring text = GetComboItemText(dis->hwndItem, static_cast<int>(dis->itemID));
        if (!text.empty()) {
            SetBkMode(memDC, TRANSPARENT);
            SetTextColor(memDC, selected ? RGB(255, 255, 255) : kColTextPrimary);
            HGDIOBJ oldFont = SelectObject(memDC, app.fontRegular);
            RECT textRc{ S(10), 0, std::max(S(12), w - S(8)), h };
            DrawTextW(memDC, text.c_str(), -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(memDC, oldFont);
        }
    }

    BitBlt(dis->hDC, rc.left, rc.top, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

LRESULT CALLBACK ModernComboSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData)
{
    auto* app = reinterpret_cast<AppState*>(dwRefData);
    if (app) {
        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_NCPAINT:
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            PaintModernComboBox(*app, hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            auto& st = app->comboStates[hwnd];
            if (!st.tracking) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                st.tracking = true;
            }
            if (!st.hovered) {
                st.hovered = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_MOUSELEAVE: {
            auto& st = app->comboStates[hwnd];
            st.tracking = false;
            if (st.hovered) {
                st.hovered = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ENABLE: {
            LRESULT lr = DefSubclassProc(hwnd, msg, wParam, lParam);
            InvalidateRect(hwnd, nullptr, FALSE);
            return lr;
        }
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, ModernComboSubclassProc, 2);
            break;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK OwnerDrawBtnSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData)
{
    auto* app = reinterpret_cast<AppState*>(dwRefData);
    if (app) {
        auto& st = app->buttonStates[hwnd];
        switch (msg) {
        case WM_MOUSEMOVE:
            if (!st.tracking) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                st.tracking = true;
            }
            if (!st.hovered) {
                st.hovered = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            st.tracking = false;
            if (st.hovered) {
                st.hovered = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, OwnerDrawBtnSubclassProc, 1);
            break;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

std::wstring GetDefaultVideosFolder() {
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &path)) && path) {
        std::wstring result(path);
        CoTaskMemFree(path);
        return result;
    }
    return L".";
}

std::wstring BrowseForFolder(HWND owner) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return {};
    }

    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(L"Kaptiv — Kayıt Klasörü Seç");

    if (SUCCEEDED(dialog->Show(owner))) {
        ComPtr<IShellItem> item;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                std::wstring result(path);
                CoTaskMemFree(path);
                return result;
            }
        }
    }
    return {};
}

void OpenRecordingsFolder(const AppState& app) {
    if (app.outputFolder.empty()) return;
    SHCreateDirectoryExW(nullptr, app.outputFolder.c_str(), nullptr);
    ShellExecuteW(app.hwnd, L"open", app.outputFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void PopulateSources(AppState& app) {
    SendMessageW(app.cbSource, CB_RESETCONTENT, 0, 0);
    app.sources = EnumerateCaptureSources(app.hwnd);
    for (const auto& s : app.sources) {
        SendMessageW(app.cbSource, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.label.c_str()));
    }
    if (!app.sources.empty()) {
        SendMessageW(app.cbSource, CB_SETCURSEL, 0, 0);
    }
}

void PopulateWebcams(AppState& app) {
    SendMessageW(app.cbWebcam, CB_RESETCONTENT, 0, 0);
    app.webcamDevices.clear();
    app.webcamDevices.push_back({ kWebcamDisabledId, L"Kapalı" });
    for (auto& d : EnumerateWebcamDevices()) {
        app.webcamDevices.push_back(std::move(d));
    }
    for (const auto& d : app.webcamDevices) {
        SendMessageW(app.cbWebcam, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.name.c_str()));
    }
    SendMessageW(app.cbWebcam, CB_SETCURSEL, 0, 0);
}

void PopulateAudioDevices(AppState& app) {
    SendMessageW(app.cbLoopback, CB_RESETCONTENT, 0, 0);
    app.loopbackDevices.clear();
    app.loopbackDevices.push_back({ L"", L"Varsayılan Sistem Sesi (Loopback)" });
    app.loopbackDevices.push_back({ kAudioDisabledId, L"Kapalı" });
    for (auto& d : EnumerateAudioDevices(false)) {
        app.loopbackDevices.push_back(std::move(d));
    }
    for (const auto& d : app.loopbackDevices) {
        SendMessageW(app.cbLoopback, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.name.c_str()));
    }
    SendMessageW(app.cbLoopback, CB_SETCURSEL, 0, 0);

    SendMessageW(app.cbMic, CB_RESETCONTENT, 0, 0);
    app.micDevices.clear();
    app.micDevices.push_back({ kAudioDisabledId, L"Kapalı" });
    app.micDevices.push_back({ L"", L"Varsayılan Mikrofon" });
    for (auto& d : EnumerateAudioDevices(true)) {
        app.micDevices.push_back(std::move(d));
    }
    for (const auto& d : app.micDevices) {
        SendMessageW(app.cbMic, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.name.c_str()));
    }
    SendMessageW(app.cbMic, CB_SETCURSEL, 0, 0);
}

void UpdateTrayTooltip(AppState& app, const std::wstring& tip) {
    wcsncpy_s(app.nid.szTip, tip.c_str(), _TRUNCATE);
    app.nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &app.nid);
}

void UpdateUiState(AppState& app) {
    const auto st = app.recorder->GetStats();
    const bool stopping = app.recorder->IsStopping();
    const bool busy = st.recording || stopping;
    const BOOL settingsEnabled = busy ? FALSE : TRUE;

    EnableWindow(app.cbSource, settingsEnabled);
    EnableWindow(app.btnRefresh, settingsEnabled);
    EnableWindow(app.cbRes, settingsEnabled);
    EnableWindow(app.cbFps, settingsEnabled);
    EnableWindow(app.cbBitrate, settingsEnabled);
    EnableWindow(app.cbEncoder, settingsEnabled);
    EnableWindow(app.cbWebcam, settingsEnabled);
    const BOOL camOptsEnabled = (settingsEnabled && GetSelectedWebcamId(app) != kWebcamDisabledId) ? TRUE : FALSE;
    EnableWindow(app.cbWebcamPos, camOptsEnabled);
    EnableWindow(app.cbWebcamSize, camOptsEnabled);
    EnableWindow(app.cbLoopback, settingsEnabled);
    EnableWindow(app.cbMic, settingsEnabled);
    EnableWindow(app.btnBrowse, settingsEnabled);
    EnableWindow(app.btnOpenFolder, TRUE);
    EnableWindow(app.cbSysGain, stopping ? FALSE : TRUE);
    EnableWindow(app.cbMicGain, stopping ? FALSE : TRUE);

    EnableWindow(app.btnStartStop, stopping ? FALSE : TRUE);
    if (stopping) {
        SetWindowTextW(app.btnStartStop, L"Sonlandırılıyor...");
    } else if (st.recording) {
        SetWindowTextW(app.btnStartStop, L"Durdur (Ctrl+Shift+R)");
    } else {
        SetWindowTextW(app.btnStartStop, L"Başlat (Ctrl+Shift+R)");
    }

    EnableWindow(app.btnPause, (st.recording && !stopping) ? TRUE : FALSE);
    SetWindowTextW(app.btnPause, st.paused ? L"Devam Et" : L"Duraklat");
    EnableWindow(app.btnScreenshot, TRUE);

    // Güncelleme sekmesi butonları
    EnableWindow(app.btnCheckUpdate, app.updateBusy ? FALSE : TRUE);
    EnableWindow(app.btnInstallUpdate, (app.updateAvailable && !app.updateBusy && !busy) ? TRUE : FALSE);
    SetWindowTextW(app.btnCheckUpdate, app.updateBusy ? L"Kontrol Ediliyor..." : L"Güncellemeleri Kontrol Et");
    SetWindowTextW(app.btnAddStartMenu, app.startMenuRegistered ? L"Kısayolu Yenile" : L"Başlat Menüsüne Ekle");

    InvalidateRect(app.btnTabUpdates, nullptr, FALSE);
    InvalidateRect(app.btnStartStop, nullptr, FALSE);
    InvalidateRect(app.btnPause, nullptr, FALSE);
    InvalidateRect(app.btnRefresh, nullptr, FALSE);
    InvalidateRect(app.btnBrowse, nullptr, FALSE);
    InvalidateRect(app.btnCheckUpdate, nullptr, FALSE);
    InvalidateRect(app.btnInstallUpdate, nullptr, FALSE);
    InvalidateRect(app.btnAddStartMenu, nullptr, FALSE);
    InvalidateRect(app.hwnd, &app.rcStatusCard, FALSE);
    if (app.activeTab == ActiveTab::Updates) {
        InvalidateRect(app.hwnd, &app.rcCardUpdate, FALSE);
        InvalidateRect(app.hwnd, &app.rcCardShortcut, FALSE);
    }

    if (stopping) {
        UpdateTrayTooltip(app, KAPTIV_APP_NAME_W L" " KAPTIV_VERSION_TAG L" - Kayıt sonlandırılıyor...");
    } else if (st.recording) {
        const int totalSec = static_cast<int>(st.elapsedSeconds);
        const int h = totalSec / 3600;
        const int m = (totalSec % 3600) / 60;
        const int s = totalSec % 60;

        wchar_t tipBuf[128]{};
        swprintf_s(tipBuf, L"%s %s - %s (%02d:%02d:%02d)",
            KAPTIV_APP_NAME_W, KAPTIV_VERSION_TAG,
            st.paused ? L"Duraklatıldı" : L"Kaydediliyor", h, m, s);
        UpdateTrayTooltip(app, tipBuf);
    } else {
        UpdateTrayTooltip(app, KAPTIV_APP_NAME_W L" " KAPTIV_VERSION_TAG L" - Hazır (Ctrl+Shift+R)");
    }
}

void StartUpdateCheckAsync(AppState& app) {
    if (app.updateBusy) return;
    if (app.updateThread.joinable()) {
        app.updateThread.join();
    }

    app.updateBusy = true;
    app.updateAvailable = false;
    app.updateStatusText = L"GitHub Releases kontrol ediliyor...";
    app.updateStatusColor = kColTextBlue;
    UpdateUiState(app);

    const HWND hwnd = app.hwnd;
    app.updateThread = std::thread([hwnd]() {
        auto* result = new UpdateCheckResult(CheckForUpdatesSync());
        if (!PostMessageW(hwnd, WM_APP_UPDATE_CHECK_DONE, 0, reinterpret_cast<LPARAM>(result))) {
            delete result;
        }
    });
}

void StartUpdateInstallAsync(AppState& app) {
    if (app.updateBusy || !app.updateAvailable || app.updateDownloadUrl.empty()) return;
    if (app.recorder->IsRecording() || app.recorder->IsStopping()) {
        MessageBoxW(app.hwnd, L"Güncelleme başlatmadan önce aktif kaydı durdurun.", L"Kaptiv", MB_ICONWARNING);
        return;
    }
    if (app.updateThread.joinable()) {
        app.updateThread.join();
    }

    app.updateBusy = true;
    app.updateStatusText = L"Yeni sürüm indiriliyor (" + app.updateLatestTag + L")...";
    app.updateStatusColor = kColTextBlue;
    UpdateUiState(app);

    const HWND hwnd = app.hwnd;
    const std::wstring url = app.updateDownloadUrl;
    app.updateThread = std::thread([hwnd, url]() {
        auto* result = new UpdateInstallResult(DownloadAndLaunchUpdate(
            url,
            [hwnd](uint64_t downloaded, uint64_t total) {
                PostMessageW(hwnd, WM_APP_UPDATE_PROGRESS,
                    static_cast<WPARAM>(downloaded / 1024),
                    static_cast<LPARAM>(total / 1024));
            }));
        if (!PostMessageW(hwnd, WM_APP_UPDATE_INSTALL_DONE, 0, reinterpret_cast<LPARAM>(result))) {
            delete result;
        }
    });
}

void StopRecordingAsync(AppState& app, bool fromWindowClosed) {
    if (!app.recorder->IsRecording() || app.recorder->IsStopping()) {
        return;
    }

    const auto st = app.recorder->GetStats();
    app.pendingStopMessage =
        (fromWindowClosed ? L"Hedef pencere kapandı. Kaydedildi: " : L"Son kayıt: ") + st.outputFilePath;

    // 4 saniyelik arayüz güvenlik ağı (watchdog): WM_APP_STOP_FINISHED gecikirse arayüzü zorla Hazır'a döndür
    SetTimer(app.hwnd, ID_TIMER_STOP_WATCHDOG, 4000, nullptr);

    const HWND hwnd = app.hwnd;
    app.recorder->StopAsync([hwnd]() {
        PostMessageW(hwnd, WM_APP_STOP_FINISHED, 0, 0);
    });
    UpdateUiState(app);
}

void ToggleRecording(AppState& app) {
    if (app.recorder->IsStopping()) {
        return;
    }
    if (app.recorder->IsRecording()) {
        StopRecordingAsync(app, false);
        return;
    }

    const LRESULT srcIdx = SendMessageW(app.cbSource, CB_GETCURSEL, 0, 0);
    if (srcIdx < 0 || static_cast<size_t>(srcIdx) >= app.sources.size()) {
        MessageBoxW(app.hwnd, L"Lütfen bir monitör veya pencere seçin.", L"Kaptiv", MB_ICONWARNING);
        return;
    }

    const LRESULT resIdx = SendMessageW(app.cbRes, CB_GETCURSEL, 0, 0);
    const LRESULT fpsIdx = SendMessageW(app.cbFps, CB_GETCURSEL, 0, 0);
    const LRESULT brIdx = SendMessageW(app.cbBitrate, CB_GETCURSEL, 0, 0);

    RecordingConfig cfg{};
    cfg.source = app.sources[static_cast<size_t>(srcIdx)];
    if (cfg.source.type == CaptureSourceType::Window && !IsWindow(cfg.source.window)) {
        PopulateSources(app);
        MessageBoxW(app.hwnd, L"Seçilen pencere artık açık değil. Lütfen geçerli bir kaynak seçin.", L"Kaptiv", MB_ICONWARNING);
        return;
    }
    cfg.targetWidth = (resIdx >= 0 && static_cast<size_t>(resIdx) < std::size(kResolutions))
        ? kResolutions[resIdx].width : 0;
    cfg.targetHeight = (resIdx >= 0 && static_cast<size_t>(resIdx) < std::size(kResolutions))
        ? kResolutions[resIdx].height : 0;
    cfg.fps = (fpsIdx >= 0 && static_cast<size_t>(fpsIdx) < std::size(kFpsOptions))
        ? kFpsOptions[fpsIdx] : 60;
    cfg.bitrateKbps = (brIdx >= 0 && static_cast<size_t>(brIdx) < std::size(kBitrateKbpsOptions))
        ? kBitrateKbpsOptions[brIdx] : 12000;
    cfg.encoderMode = GetSelectedEncoderMode(app);
    cfg.webcamDeviceId = GetSelectedWebcamId(app);
    cfg.webcamPosition = GetSelectedWebcamPosition(app);
    cfg.webcamSize = GetSelectedWebcamSize(app);
    cfg.loopbackDeviceId = GetSelectedLoopbackId(app);
    cfg.micDeviceId = GetSelectedMicId(app);
    cfg.loopbackGain = GetSelectedSysGain(app);
    cfg.micGain = GetSelectedMicGain(app);
    cfg.outputFolder = app.outputFolder;

    if (app.audioMonitor) {
        const bool wasMonitoring = app.audioMonitor->IsRunning();
        app.audioMonitor->Stop();
        if (wasMonitoring) {
            Sleep(100);
        }
    }

    std::wstring error;
    const HWND hwnd = app.hwnd;
    HRESULT hr = app.recorder->Start(
        cfg,
        [hwnd]() { PostMessageW(hwnd, WM_APP_CAPTURE_CLOSED, 0, 0); },
        [hwnd](const std::wstring& warning) {
            auto* copy = new std::wstring(warning);
            if (!PostMessageW(hwnd, WM_APP_AUDIO_WARNING, 0, reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        },
        error);

    if (FAILED(hr)) {
        MessageBoxW(app.hwnd, error.c_str(), L"Kaptiv - Kayıt Hatası", MB_ICONERROR);
        RestartAudioPreview(app);
    } else {
        app.lastMessage.clear();
        app.audioWarning.clear();
        app.pulseOn = true;
    }
    UpdateUiState(app);
}

void ShowTrayMenu(AppState& app) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    const bool visible = IsWindowVisible(app.hwnd) != FALSE;
    const bool recording = app.recorder->IsRecording();
    const bool paused = app.recorder->IsPaused();
    const bool stopping = app.recorder->IsStopping();

    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, visible ? L"Pencereyi Gizle" : L"Pencereyi Göster");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SCREENSHOT, L"Ekran Görüntüsü Al (Ctrl+Shift+S)");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN_FOLDER, L"Kayıtlar Klasörünü Aç");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (stopping ? MF_GRAYED : 0), IDM_TRAY_REC,
        recording ? L"Kaydı Durdur (Ctrl+Shift+R)" : L"Kaydı Başlat (Ctrl+Shift+R)");
    AppendMenuW(menu, MF_STRING | ((recording && !stopping) ? 0 : MF_GRAYED), IDM_TRAY_PAUSE,
        paused ? L"Devam Et (Ctrl+Shift+P)" : L"Duraklat (Ctrl+Shift+P)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Çıkış");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(app.hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, app.hwnd, nullptr);
    PostMessageW(app.hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void DrawVuMeter(AppState& app, const DRAWITEMSTRUCT* dis, const VuMeterState& state, bool enabled) {
    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    HDC memDC = CreateCompatibleDC(dis->hDC);
    HBITMAP memBmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    const RECT localRc{ 0, 0, w, h };
    FillRect(memDC, &localRc, app.brushCardBg);

    Gdiplus::Graphics g(memDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const float radius = static_cast<float>(S(4));
    const Gdiplus::Color trackBg = enabled ? ToGdip(kColWindowBg) : Gdiplus::Color(255, 22, 24, 29);
    const Gdiplus::Color trackBorder = enabled ? ToGdip(kColCardBorder) : Gdiplus::Color(255, 36, 40, 48);
    FillAndStrokeRoundRect(g, localRc, radius, trackBg, trackBorder, 1.0f);

    const float innerX = 1.5f;
    const float innerY = 1.5f;
    const float innerW = std::max(0.0f, static_cast<float>(w) - 3.5f);
    const float innerH = std::max(0.0f, static_cast<float>(h) - 3.5f);

    if (enabled && innerW > 2.0f && innerH > 1.0f) {
        Gdiplus::GraphicsPath clipPath;
        AddRoundRectPath(clipPath, innerX, innerY, innerW, innerH, std::max(1.5f, radius - 1.5f));
        g.SetClip(&clipPath);

        constexpr float kYellowStart = 0.72f;
        constexpr float kRedStart = 0.90f;

        const float lvl = std::clamp(state.level, 0.0f, 1.0f);
        if (lvl > 0.002f) {
            const float greenEnd = std::min(lvl, kYellowStart);
            if (greenEnd > 0.0f) {
                Gdiplus::SolidBrush brGreen(Gdiplus::Color(255, 34, 197, 94));
                g.FillRectangle(&brGreen, innerX, innerY, innerW * greenEnd + 0.5f, innerH);
            }
            if (lvl > kYellowStart) {
                const float yellowEnd = std::min(lvl, kRedStart);
                Gdiplus::SolidBrush brYellow(Gdiplus::Color(255, 245, 158, 11));
                g.FillRectangle(&brYellow,
                    innerX + innerW * kYellowStart,
                    innerY,
                    innerW * (yellowEnd - kYellowStart) + 0.5f,
                    innerH);
            }
            if (lvl > kRedStart) {
                Gdiplus::SolidBrush brRed(Gdiplus::Color(255, 239, 68, 68));
                g.FillRectangle(&brRed,
                    innerX + innerW * kRedStart,
                    innerY,
                    innerW * (lvl - kRedStart) + 0.5f,
                    innerH);
            }
        }

        const float pk = std::clamp(state.peakHold, 0.0f, 1.0f);
        if (pk > 0.015f) {
            Gdiplus::Color pkCol = Gdiplus::Color(230, 134, 239, 172);
            if (pk >= kRedStart) pkCol = Gdiplus::Color(255, 252, 165, 165);
            else if (pk >= kYellowStart) pkCol = Gdiplus::Color(245, 253, 224, 71);

            const float pkW = std::max(2.0f, static_cast<float>(S(2)));
            const float pkX = std::clamp(innerX + innerW * pk - pkW, innerX, innerX + innerW - pkW);
            Gdiplus::SolidBrush pkBrush(pkCol);
            g.FillRectangle(&pkBrush, pkX, innerY, pkW, innerH);
        }

        Gdiplus::Pen tickPen(Gdiplus::Color(90, 15, 17, 22), 1.0f);
        g.DrawLine(&tickPen, innerX + innerW * kYellowStart, innerY, innerX + innerW * kYellowStart, innerY + innerH);
        g.DrawLine(&tickPen, innerX + innerW * kRedStart, innerY, innerX + innerW * kRedStart, innerY + innerH);
        g.ResetClip();
    }

    BitBlt(dis->hDC, rc.left, rc.top, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

void DrawOwnerDrawButton(AppState& app, const DRAWITEMSTRUCT* dis) {
    const HWND btn = dis->hwndItem;
    const int id = static_cast<int>(dis->CtlID);
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool focused = (dis->itemState & ODS_FOCUS) != 0;
    const bool hovered = app.buttonStates[btn].hovered && !disabled;

    const RECT rc = dis->rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    HDC memDC = CreateCompatibleDC(dis->hDC);
    HBITMAP memBmp = CreateCompatibleBitmap(dis->hDC, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    const bool isTabBtn = (id == IDC_TAB_RECORD || id == IDC_TAB_UPDATES);
    const bool insideCard = (
        id == IDC_BTN_REFRESH || id == IDC_BTN_BROWSE || id == IDC_BTN_OPEN_FOLDER ||
        id == IDC_BTN_CHECK_UPDATE || id == IDC_BTN_INSTALL_UPDATE || id == IDC_BTN_ADD_STARTMENU);

    const RECT localRc{ 0, 0, w, h };
    FillRect(memDC, &localRc, insideCard ? app.brushCardBg : app.brushWindowBg);

    Gdiplus::Graphics g(memDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const bool isRecording = app.recorder && app.recorder->IsRecording();
    const bool isPaused = app.recorder && app.recorder->IsPaused();
    const bool isStopping = app.recorder && app.recorder->IsStopping();

    COLORREF fillCol = RGB(37, 41, 50);
    COLORREF borderCol = RGB(58, 65, 80);
    COLORREF textCol = kColTextPrimary;
    bool drawLiveDot = false;
    bool drawUpdateDot = false;

    if (isTabBtn) {
        const bool selected =
            (id == IDC_TAB_RECORD && app.activeTab == ActiveTab::Record) ||
            (id == IDC_TAB_UPDATES && app.activeTab == ActiveTab::Updates);
        if (selected) {
            fillCol = RGB(37, 99, 235);
            borderCol = RGB(96, 165, 250);
            textCol = RGB(255, 255, 255);
        } else {
            fillCol = hovered ? RGB(36, 40, 50) : RGB(26, 29, 36);
            borderCol = hovered ? RGB(64, 72, 88) : RGB(42, 47, 58);
            textCol = hovered ? kColTextPrimary : kColTextSecondary;
        }
        if (id == IDC_TAB_UPDATES && app.updateAvailable) {
            drawUpdateDot = true;
        }
    } else if (id == IDC_BTN_START_STOP) {
        if (disabled || isStopping) {
            fillCol = RGB(38, 46, 64);
            borderCol = RGB(52, 66, 94);
            textCol = RGB(148, 163, 184);
        } else if (isRecording) {
            fillCol = pressed ? RGB(194, 38, 36) : (hovered ? RGB(239, 68, 68) : RGB(229, 57, 53));
            borderCol = RGB(248, 113, 113);
            textCol = RGB(255, 255, 255);
            drawLiveDot = true;
        } else {
            fillCol = pressed ? RGB(29, 78, 216) : (hovered ? RGB(59, 130, 246) : RGB(37, 99, 235));
            borderCol = RGB(96, 165, 250);
            textCol = RGB(255, 255, 255);
        }
    } else if (id == IDC_BTN_CHECK_UPDATE) {
        if (disabled) {
            fillCol = RGB(34, 42, 60);
            borderCol = RGB(48, 60, 84);
            textCol = RGB(148, 163, 184);
        } else {
            fillCol = pressed ? RGB(29, 78, 216) : (hovered ? RGB(59, 130, 246) : RGB(37, 99, 235));
            borderCol = RGB(96, 165, 250);
            textCol = RGB(255, 255, 255);
        }
    } else if (id == IDC_BTN_INSTALL_UPDATE) {
        if (disabled) {
            fillCol = RGB(30, 34, 42);
            borderCol = RGB(45, 50, 62);
            textCol = RGB(92, 100, 116);
        } else {
            fillCol = pressed ? RGB(21, 128, 61) : (hovered ? RGB(34, 197, 94) : RGB(22, 163, 74));
            borderCol = RGB(74, 222, 128);
            textCol = RGB(255, 255, 255);
        }
    } else if (id == IDC_BTN_SCREENSHOT) {
        fillCol = pressed ? RGB(15, 118, 110) : (hovered ? RGB(20, 184, 166) : RGB(13, 148, 136));
        borderCol = RGB(45, 212, 191);
        textCol = RGB(255, 255, 255);
    } else if (id == IDC_BTN_PAUSE) {
        if (disabled) {
            fillCol = RGB(30, 34, 42);
            borderCol = RGB(45, 50, 62);
            textCol = RGB(92, 100, 116);
        } else {
            fillCol = pressed ? RGB(217, 119, 6) : (hovered ? RGB(251, 191, 36) : RGB(245, 158, 11));
            borderCol = RGB(252, 211, 77);
            textCol = RGB(18, 20, 24);
        }
    } else {
        if (disabled) {
            fillCol = RGB(28, 31, 38);
            borderCol = RGB(42, 47, 58);
            textCol = RGB(92, 100, 116);
        } else {
            fillCol = pressed ? RGB(31, 35, 43) : (hovered ? RGB(50, 56, 70) : RGB(37, 41, 50));
            borderCol = hovered ? RGB(82, 92, 112) : RGB(58, 65, 80);
            textCol = kColTextPrimary;
        }
    }

    const bool compactCardBtn = (id == IDC_BTN_REFRESH || id == IDC_BTN_BROWSE || id == IDC_BTN_OPEN_FOLDER);
    const float radius = static_cast<float>(S(isTabBtn ? 7 : (compactCardBtn ? 6 : 8)));
    FillAndStrokeRoundRect(
        g, localRc, radius,
        ToGdip(fillCol),
        ToGdip(focused && !disabled && !isTabBtn ? RGB(147, 197, 253) : borderCol),
        focused && !disabled && !isTabBtn ? 1.5f : 1.0f);

    wchar_t text[128]{};
    GetWindowTextW(btn, text, static_cast<int>(std::size(text)));

    SetBkMode(memDC, TRANSPARENT);
    SetTextColor(memDC, textCol);
    HGDIOBJ oldFont = SelectObject(memDC, compactCardBtn ? app.fontRegular : app.fontSemiBold);

    RECT textRc = localRc;
    if (drawLiveDot) {
        SIZE sz{};
        GetTextExtentPoint32W(memDC, text, static_cast<int>(wcslen(text)), &sz);
        const int dotSize = S(8);
        const int gap = S(7);
        const int totalW = dotSize + gap + sz.cx;
        const int startX = (w - totalW) / 2;
        const int dotY = (h - dotSize) / 2;

        const BYTE dotAlpha = (isPaused || app.pulseOn) ? 255 : 95;
        Gdiplus::SolidBrush dotBrush(Gdiplus::Color(dotAlpha, 255, 255, 255));
        g.FillEllipse(&dotBrush,
            static_cast<float>(startX),
            static_cast<float>(dotY),
            static_cast<float>(dotSize),
            static_cast<float>(dotSize));

        textRc.left = startX + dotSize + gap;
        DrawTextW(memDC, text, -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else if (drawUpdateDot) {
        SIZE sz{};
        GetTextExtentPoint32W(memDC, text, static_cast<int>(wcslen(text)), &sz);
        const int dotSize = S(7);
        const int gap = S(6);
        const int totalW = sz.cx + gap + dotSize;
        const int startX = (w - totalW) / 2;
        textRc.left = startX;
        DrawTextW(memDC, text, -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        Gdiplus::SolidBrush updDot(Gdiplus::Color(255, 74, 222, 128));
        g.FillEllipse(&updDot,
            static_cast<float>(startX + sz.cx + gap),
            static_cast<float>((h - dotSize) / 2),
            static_cast<float>(dotSize),
            static_cast<float>(dotSize));
    } else {
        DrawTextW(memDC, text, -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    SelectObject(memDC, oldFont);

    BitBlt(dis->hDC, rc.left, rc.top, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

void PaintMainWindow(AppState& app) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(app.hwnd, &ps);

    RECT clientRc{};
    GetClientRect(app.hwnd, &clientRc);
    const int w = clientRc.right - clientRc.left;
    const int h = clientRc.bottom - clientRc.top;

    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    // 1. Derin kömür grisi ana zemin
    FillRect(memDC, &clientRc, app.brushWindowBg);

    Gdiplus::Graphics g(memDC);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    // 2. Üst Başlık Şeridi (Simge + Kaptiv + Merkezi Sürüm; sağda Kayıt/Güncellemeler sekmeleri)
    {
        if (app.trayIcon) {
            DrawIconEx(memDC, S(16), S(16), app.trayIcon, S(18), S(18), 0, nullptr, DI_NORMAL);
        }

        SetBkMode(memDC, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(memDC, app.fontTitle);
        SetTextColor(memDC, kColTextPrimary);
        RECT rcBrand{ S(40), S(12), S(115), S(38) };
        DrawTextW(memDC, KAPTIV_APP_NAME_W, -1, &rcBrand, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, app.fontSmall);
        SetTextColor(memDC, kColTextMuted);
        RECT rcSub{ S(104), S(15), S(338), S(38) };
        DrawTextW(memDC, KAPTIV_VERSION_TAG L" · Windows Ekran Kaydedici", -1, &rcSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, oldFont);
    }

    const float cardRadius = static_cast<float>(S(10));

    // 3. Aktif Sekme Kartları
    if (app.activeTab == ActiveTab::Record) {
        FillAndStrokeRoundRect(g, app.rcCardVideo, cardRadius, ToGdip(kColCardBg), ToGdip(kColCardBorder), 1.0f);
        FillAndStrokeRoundRect(g, app.rcCardAudio, cardRadius, ToGdip(kColCardBg), ToGdip(kColCardBorder), 1.0f);
        FillAndStrokeRoundRect(g, app.rcFolderBox, static_cast<float>(S(8)),
            ToGdip(kColInputBg), ToGdip(kColInputBorder), 1.0f);

        SetBkMode(memDC, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(memDC, app.fontSection);
        SetTextColor(memDC, kColTextMuted);

        RECT rcSec1{ app.rcCardVideo.left + S(14), app.rcCardVideo.top + S(10),
                     app.rcCardVideo.right - S(14), app.rcCardVideo.top + S(26) };
        DrawTextW(memDC, L"GÖRÜNTÜ VE KODLAMA", -1, &rcSec1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT rcSec2{ app.rcCardAudio.left + S(14), app.rcCardAudio.top + S(10),
                     app.rcCardAudio.left + S(260), app.rcCardAudio.top + S(26) };
        DrawTextW(memDC, L"SES, KAZANÇ VE ÇIKTI", -1, &rcSec2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT rcGainHdr{ S(444), app.rcCardAudio.top + S(10),
                        S(534), app.rcCardAudio.top + S(26) };
        DrawTextW(memDC, L"KAZANÇ", -1, &rcGainHdr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, oldFont);
    } else {
        // Güncellemeler Sekmesi Kartları
        FillAndStrokeRoundRect(g, app.rcCardUpdate, cardRadius, ToGdip(kColCardBg), ToGdip(kColCardBorder), 1.0f);
        FillAndStrokeRoundRect(g, app.rcNotesBox, static_cast<float>(S(6)),
            ToGdip(kColInputBg), ToGdip(kColInputBorder), 1.0f);
        FillAndStrokeRoundRect(g, app.rcCardShortcut, cardRadius, ToGdip(kColCardBg), ToGdip(kColCardBorder), 1.0f);

        SetBkMode(memDC, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(memDC, app.fontSection);
        SetTextColor(memDC, kColTextMuted);

        RECT rcSecUpd{ app.rcCardUpdate.left + S(14), app.rcCardUpdate.top + S(10),
                       app.rcCardUpdate.right - S(14), app.rcCardUpdate.top + S(26) };
        DrawTextW(memDC, L"GÜNCELLEME MERKEZİ (GITHUB RELEASES)", -1, &rcSecUpd, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, app.fontSemiBold);
        SetTextColor(memDC, kColTextPrimary);
        RECT rcCurVer{ app.rcCardUpdate.left + S(14), app.rcCardUpdate.top + S(32),
                       app.rcCardUpdate.right - S(14), app.rcCardUpdate.top + S(52) };
        DrawTextW(memDC, L"Mevcut Sürüm: " KAPTIV_VERSION_TAG L"   ·   Windows 10 (64-bit) Statik /MT",
            -1, &rcCurVer, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, app.fontRegular);
        SetTextColor(memDC, app.updateStatusColor);
        RECT rcUpdSt{ app.rcCardUpdate.left + S(14), app.rcCardUpdate.top + S(54),
                      app.rcCardUpdate.right - S(14), app.rcCardUpdate.top + S(74) };
        DrawTextW(memDC, app.updateStatusText.c_str(), -1, &rcUpdSt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        SelectObject(memDC, app.fontSection);
        SetTextColor(memDC, kColTextMuted);
        RECT rcNotesLbl{ app.rcCardUpdate.left + S(14), app.rcCardUpdate.top + S(78),
                         app.rcCardUpdate.right - S(14), app.rcCardUpdate.top + S(94) };
        DrawTextW(memDC, L"SÜRÜM NOTLARI", -1, &rcNotesLbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Kart 2: Başlat Menüsü Entegrasyonu
        RECT rcSecSc{ app.rcCardShortcut.left + S(14), app.rcCardShortcut.top + S(10),
                      app.rcCardShortcut.right - S(14), app.rcCardShortcut.top + S(26) };
        DrawTextW(memDC, L"BAŞLAT MENÜSÜ ENTEGRASYONU", -1, &rcSecSc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(memDC, app.fontSemiBold);
        SetTextColor(memDC, app.startMenuRegistered ? kColTextGreen : kColTextWarning);
        RECT rcScSt{ app.rcCardShortcut.left + S(14), app.rcCardShortcut.top + S(34),
                     app.rcCardShortcut.left + S(350), app.rcCardShortcut.top + S(54) };
        DrawTextW(memDC, app.startMenuStatusText.c_str(), -1, &rcScSt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        SelectObject(memDC, app.fontSmall);
        SetTextColor(memDC, kColTextMuted);
        RECT rcScSub{ app.rcCardShortcut.left + S(14), app.rcCardShortcut.top + S(56),
                      app.rcCardShortcut.left + S(350), app.rcCardShortcut.top + S(76) };
        DrawTextW(memDC, L"Kurulum gerektirmez · Arama kapalı olsa da Başlat'ta görünür.",
            -1, &rcScSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        SelectObject(memDC, oldFont);
    }

    // 4. Alt Durum Çubuğu (Her İki Sekmede Sabit)
    FillAndStrokeRoundRect(g, app.rcStatusCard, cardRadius, ToGdip(kColCardBg), ToGdip(kColCardBorder), 1.0f);
    {
        const auto st = app.recorder->GetStats();
        const bool stopping = app.recorder->IsStopping();
        const bool hasWarning = !app.audioWarning.empty();

        Gdiplus::Color dotColor(255, 34, 197, 94);
        Gdiplus::Color haloColor(45, 34, 197, 94);
        if (stopping) {
            dotColor = Gdiplus::Color(255, 59, 130, 246);
            haloColor = Gdiplus::Color(55, 59, 130, 246);
        } else if (st.recording && st.paused) {
            dotColor = Gdiplus::Color(255, 245, 158, 11);
            haloColor = Gdiplus::Color(55, 245, 158, 11);
        } else if (st.recording) {
            dotColor = Gdiplus::Color(app.pulseOn ? 255 : 135, 239, 68, 68);
            haloColor = Gdiplus::Color(app.pulseOn ? 70 : 20, 239, 68, 68);
        } else if (hasWarning) {
            dotColor = Gdiplus::Color(255, 245, 158, 11);
            haloColor = Gdiplus::Color(55, 245, 158, 11);
        }

        const int dotX = app.rcStatusCard.left + S(16);
        const int dotY = app.rcStatusCard.top + S(14);
        const int dotD = S(9);
        const int haloPad = S(3);

        Gdiplus::SolidBrush haloBrush(haloColor);
        g.FillEllipse(&haloBrush,
            static_cast<float>(dotX - haloPad),
            static_cast<float>(dotY - haloPad),
            static_cast<float>(dotD + haloPad * 2),
            static_cast<float>(dotD + haloPad * 2));

        Gdiplus::SolidBrush dotBrush(dotColor);
        g.FillEllipse(&dotBrush,
            static_cast<float>(dotX),
            static_cast<float>(dotY),
            static_cast<float>(dotD),
            static_cast<float>(dotD));

        std::wstring line1;
        std::wstring line2;
        COLORREF line2Color = kColTextMuted;
        const bool showShotNotice = (!app.screenshotNotice.empty() && GetTickCount64() < app.screenshotNoticeUntil);

        if (stopping) {
            line1 = L"Sonlandırılıyor...   ·   fMP4 parçaları diske yazılıyor";
            line2 = L"Lütfen bekleyin, dosya güvenli şekilde kapatılıyor.";
        } else if (st.recording) {
            const int totalSec = static_cast<int>(st.elapsedSeconds);
            const int hh = totalSec / 3600;
            const int mm = (totalSec % 3600) / 60;
            const int ss = totalSec % 60;
            const std::wstring sizeStr = FormatFileSize(st.approxFileBytes);

            wchar_t buf[512]{};
            swprintf_s(buf,
                L"%s  %02d:%02d:%02d  ·  %s  ·  Kare: %llu  ·  %s",
                st.paused ? L"DURAKLATILDI" : L"KAYDEDİLİYOR",
                hh, mm, ss,
                sizeStr.c_str(),
                static_cast<unsigned long long>(st.encodedVideoFrames),
                st.encoderName.c_str());
            line1 = buf;

            if (showShotNotice) {
                line2 = app.screenshotNotice;
                line2Color = kColTextGreen;
            } else if (hasWarning) {
                line2 = L"Ses Uyarısı: " + app.audioWarning;
                line2Color = kColTextWarning;
            } else {
                line2 = L"Çıktı: " + st.outputFilePath;
            }
        } else {
            line1 = L"Hazır   ·   " KAPTIV_VERSION_TAG L"   ·   " + st.encoderName;
            if (showShotNotice) {
                line2 = app.screenshotNotice;
                line2Color = kColTextGreen;
            } else if (hasWarning) {
                line2 = L"Ses Uyarısı: " + app.audioWarning;
                line2Color = kColTextWarning;
            } else if (!app.lastMessage.empty()) {
                line2 = app.lastMessage;
            } else {
                line2 = L"Kısayollar: Ctrl+Shift+R (Kayıt) · Ctrl+Shift+P (Duraklat) · Ctrl+Shift+S (PNG)";
            }
        }

        SetBkMode(memDC, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(memDC, app.fontSemiBold);
        SetTextColor(memDC, kColTextPrimary);
        RECT rcL1{ app.rcStatusCard.left + S(34), app.rcStatusCard.top + S(7),
                   app.rcStatusCard.right - S(14), app.rcStatusCard.top + S(27) };
        DrawTextW(memDC, line1.c_str(), -1, &rcL1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        SelectObject(memDC, app.fontSmall);
        SetTextColor(memDC, line2Color);
        RECT rcL2{ app.rcStatusCard.left + S(34), app.rcStatusCard.top + S(26),
                   app.rcStatusCard.right - S(14), app.rcStatusCard.bottom - S(6) };
        DrawTextW(memDC, line2.c_str(), -1, &rcL2,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | (hasWarning ? DT_END_ELLIPSIS : DT_PATH_ELLIPSIS));

        SelectObject(memDC, oldFont);
    }

    BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDC);

    EndPaint(app.hwnd, &ps);
}

void CreateControls(AppState& app) {
    app.dpi = GetDpiForWindow(app.hwnd);
    auto S = [dpi = app.dpi](int v) { return Scale(v, dpi); };

    app.fontRegular = CreateFontW(
        -S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    app.fontSemiBold = CreateFontW(
        -S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    app.fontTitle = CreateFontW(
        -S(18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    app.fontSection = CreateFontW(
        -S(11), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    app.fontSmall = CreateFontW(
        -S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    app.brushWindowBg = CreateSolidBrush(kColWindowBg);
    app.brushCardBg = CreateSolidBrush(kColCardBg);
    app.brushInputBg = CreateSolidBrush(kColInputBg);

    auto makeCtrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                        int x, int y, int w, int h, int id, HFONT font = nullptr) -> HWND
    {
        HWND ctrl = CreateWindowExW(
            0, cls, text, WS_CHILD | WS_VISIBLE | style,
            S(x), S(y), S(w), S(h),
            app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : app.fontRegular), TRUE);
        return ctrl;
    };

    auto makeModernBtn = [&](const wchar_t* text, int x, int y, int w, int h, int id) -> HWND {
        HWND btn = makeCtrl(L"BUTTON", text, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id, app.fontSemiBold);
        SetWindowSubclass(btn, OwnerDrawBtnSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&app));
        return btn;
    };

    auto makeModernCombo = [&](int x, int y, int w, int dropH, int id, bool vscroll = false) -> HWND {
        const DWORD st = CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_TABSTOP | (vscroll ? WS_VSCROLL : 0);
        HWND cb = makeCtrl(L"COMBOBOX", L"", st, x, y, w, dropH, id, app.fontRegular);
        SendMessageW(cb, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), S(20));
        SendMessageW(cb, CB_SETITEMHEIGHT, 0, S(24));
        ApplyDarkComboTheme(cb);
        SetWindowSubclass(cb, ModernComboSubclassProc, 2, reinterpret_cast<DWORD_PTR>(&app));
        return cb;
    };

    auto addRec = [&](HWND h) -> HWND { app.recordControls.push_back(h); return h; };
    auto addUpd = [&](HWND h) -> HWND { app.updateControls.push_back(h); return h; };

    // Üst Sekme Seçici (Kayıt / Güncellemeler)
    app.btnTabRecord  = makeModernBtn(L"Kayıt",         344, 12,  76, 26, IDC_TAB_RECORD);
    app.btnTabUpdates = makeModernBtn(L"Güncellemeler", 426, 12, 122, 26, IDC_TAB_UPDATES);

    // Kart geometrileri
    app.rcCardVideo    = { S(16), S(50),  S(548), S(294) };
    app.rcCardAudio    = { S(16), S(306), S(548), S(488) };
    app.rcCardUpdate   = { S(16), S(50),  S(548), S(424) };
    app.rcNotesBox     = { S(30), S(148), S(534), S(364) };
    app.rcCardShortcut = { S(16), S(436), S(548), S(532) };
    app.rcStatusCard   = { S(16), S(546), S(548), S(598) };

    constexpr int labelX = 30;
    constexpr int labelW = 128;
    constexpr int ctrlX  = 164;
    constexpr int fullW  = 370;

    // ==================== KAYIT SEKMESİ ====================
    int y = 84;
    addRec(makeCtrl(L"STATIC", L"Görüntü Kaynağı:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbSource = addRec(makeModernCombo(ctrlX, y, 284, 240, IDC_COMBO_SOURCE, true));
    app.btnRefresh = addRec(makeModernBtn(L"Yenile", ctrlX + 292, y, 78, 26, IDC_BTN_REFRESH));

    y += 34;
    addRec(makeCtrl(L"STATIC", L"Çözünürlük:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbRes = addRec(makeModernCombo(ctrlX, y, 184, 160, IDC_COMBO_RES));
    addRec(makeCtrl(L"STATIC", L"FPS:", SS_RIGHT | SS_CENTERIMAGE, ctrlX + 192, y, 34, 26, 0));
    app.cbFps = addRec(makeModernCombo(ctrlX + 232, y, 138, 140, IDC_COMBO_FPS));

    y += 34;
    addRec(makeCtrl(L"STATIC", L"Bitrate (H.264):", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbBitrate = addRec(makeModernCombo(ctrlX, y, fullW, 160, IDC_COMBO_BITRATE));

    y += 34;
    addRec(makeCtrl(L"STATIC", L"Kodlayıcı:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbEncoder = addRec(makeModernCombo(ctrlX, y, fullW, 120, IDC_COMBO_ENCODER));

    y += 34;
    addRec(makeCtrl(L"STATIC", L"Kamera (PiP):", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbWebcam = addRec(makeModernCombo(ctrlX, y, fullW, 180, IDC_COMBO_WEBCAM, true));

    y += 34;
    addRec(makeCtrl(L"STATIC", L"Konum:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbWebcamPos = addRec(makeModernCombo(ctrlX, y, 174, 160, IDC_COMBO_WEBCAM_POS));
    addRec(makeCtrl(L"STATIC", L"Boyut:", SS_RIGHT | SS_CENTERIMAGE, ctrlX + 182, y, 46, 26, 0));
    app.cbWebcamSize = addRec(makeModernCombo(ctrlX + 234, y, 136, 140, IDC_COMBO_WEBCAM_SIZE));

    y = 340;
    addRec(makeCtrl(L"STATIC", L"Sistem Sesi:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbLoopback = addRec(makeModernCombo(ctrlX, y, 274, 200, IDC_COMBO_LOOPBACK, true));
    app.cbSysGain = addRec(makeModernCombo(ctrlX + 280, y, 90, 180, IDC_COMBO_SYS_GAIN));
    app.vuLoopback = addRec(makeCtrl(L"STATIC", L"", SS_OWNERDRAW, ctrlX, y + 32, fullW, 10, IDC_VU_LOOPBACK));

    y = 392;
    addRec(makeCtrl(L"STATIC", L"Mikrofon:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.cbMic = addRec(makeModernCombo(ctrlX, y, 274, 200, IDC_COMBO_MIC, true));
    app.cbMicGain = addRec(makeModernCombo(ctrlX + 280, y, 90, 180, IDC_COMBO_MIC_GAIN));
    app.vuMic = addRec(makeCtrl(L"STATIC", L"", SS_OWNERDRAW, ctrlX, y + 32, fullW, 10, IDC_VU_MIC));

    y = 448;
    addRec(makeCtrl(L"STATIC", L"Kayıt Klasörü:", SS_LEFT | SS_CENTERIMAGE, labelX, y, labelW, 26, 0));
    app.rcFolderBox = { S(ctrlX), S(y), S(ctrlX + 204), S(y + 26) };
    app.editFolder = addRec(makeCtrl(L"EDIT", app.outputFolder.c_str(),
        ES_READONLY | ES_AUTOHSCROLL, ctrlX + 6, y + 5, 192, 17, IDC_EDIT_FOLDER));
    SendMessageW(app.editFolder, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(2), S(2)));
    app.btnBrowse = addRec(makeModernBtn(L"Gözat...", ctrlX + 210, y, 76, 26, IDC_BTN_BROWSE));
    app.btnOpenFolder = addRec(makeModernBtn(L"Kayıtlar", ctrlX + 292, y, 78, 26, IDC_BTN_OPEN_FOLDER));

    y = 500;
    app.btnStartStop = addRec(makeModernBtn(L"Başlat (Ctrl+Shift+R)", 16, y, 184, 36, IDC_BTN_START_STOP));
    app.btnPause = addRec(makeModernBtn(L"Duraklat", 206, y, 88, 36, IDC_BTN_PAUSE));
    app.btnScreenshot = addRec(makeModernBtn(L"Ekran Görüntüsü (PNG)", 300, y, 168, 36, IDC_BTN_SCREENSHOT));
    app.btnTray = addRec(makeModernBtn(L"Tepsiye", 474, y, 74, 36, IDC_BTN_TRAY));

    // ==================== GÜNCELLEMELER SEKMESİ ====================
    const wchar_t* defaultNotes =
        L"Kaptiv " KAPTIV_VERSION_TAG L" kurulu.\r\n"
        L"- Native Webcam (PiP) katmanı: Media Foundation + D3D11 yuvarlatılmış bindirme\r\n"
        L"- Tek tüketicili yazıcı kuyruğu & monotonik QPC PTS (kare donması giderildi)\r\n"
        L"- Otomatik (NVENC) / Yazılım (Microsoft H.264) kodlayıcı seçimi\r\n"
        L"- Modern koyu yuvarlatılmış açılır menüler, kalıcı ayarlar (kaptiv.ini)\r\n"
        L"- Tek tıkla kayıpsız PNG ekran görüntüsü (Ctrl+Shift+S) & WinHTTP güncelleyici\r\n\r\n"
        L"Yeni sürümleri denetlemek için \"Güncellemeleri Kontrol Et\" butonuna tıklayın.";
    app.editReleaseNotes = addUpd(makeCtrl(
        L"EDIT", defaultNotes,
        ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
        36, 154, 492, 204, IDC_EDIT_RELEASE_NOTES, app.fontSmall));
    SendMessageW(app.editReleaseNotes, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(4), S(4)));

    app.btnCheckUpdate = addUpd(makeModernBtn(L"Güncellemeleri Kontrol Et", 30, 376, 246, 34, IDC_BTN_CHECK_UPDATE));
    app.btnInstallUpdate = addUpd(makeModernBtn(L"Şimdi Güncelle", 288, 376, 246, 34, IDC_BTN_INSTALL_UPDATE));
    app.btnAddStartMenu = addUpd(makeModernBtn(L"Başlat Menüsüne Ekle", 374, 476, 160, 34, IDC_BTN_ADD_STARTMENU));

    SetWindowTheme(app.editFolder, L"DarkMode_Explorer", nullptr);
    SetWindowTheme(app.editReleaseNotes, L"DarkMode_Explorer", nullptr);

    for (const auto& r : kResolutions) {
        SendMessageW(app.cbRes, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(r.label));
    }
    SendMessageW(app.cbRes, CB_SETCURSEL, 0, 0);

    for (uint32_t fps : kFpsOptions) {
        wchar_t b[32]{};
        swprintf_s(b, L"%u FPS", fps);
        SendMessageW(app.cbFps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(b));
    }
    SendMessageW(app.cbFps, CB_SETCURSEL, 0, 0);

    for (uint32_t kbps : kBitrateKbpsOptions) {
        wchar_t b[32]{};
        swprintf_s(b, L"%u Mbps (fMP4)", kbps / 1000u);
        SendMessageW(app.cbBitrate, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(b));
    }
    SendMessageW(app.cbBitrate, CB_SETCURSEL, 0, 0);

    for (const wchar_t* encLabel : kEncoderOptions) {
        SendMessageW(app.cbEncoder, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(encLabel));
    }
    SendMessageW(app.cbEncoder, CB_SETCURSEL, 0, 0);

    for (const wchar_t* posLabel : kWebcamPosOptions) {
        SendMessageW(app.cbWebcamPos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(posLabel));
    }
    SendMessageW(app.cbWebcamPos, CB_SETCURSEL, 0, 0);

    for (const wchar_t* szLabel : kWebcamSizeOptions) {
        SendMessageW(app.cbWebcamSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(szLabel));
    }
    SendMessageW(app.cbWebcamSize, CB_SETCURSEL, 1, 0);

    for (const auto& g : kSysGainOptions) {
        SendMessageW(app.cbSysGain, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(g.label));
    }
    SendMessageW(app.cbSysGain, CB_SETCURSEL, kDefaultSysGainIdx, 0);

    for (const auto& g : kMicGainOptions) {
        SendMessageW(app.cbMicGain, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(g.label));
    }
    SendMessageW(app.cbMicGain, CB_SETCURSEL, kDefaultMicGainIdx, 0);

    PopulateSources(app);
    PopulateWebcams(app);
    PopulateAudioDevices(app);
    SwitchTab(app, ActiveTab::Record);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        app = reinterpret_cast<AppState*>(cs->lpCreateParams);
        app->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));

        EnableDarkTitleBar(hwnd);

        // Kalıcı ayarları (winshot.ini) yükle
        app->outputFolder = app->settings.outputFolder.empty()
            ? GetDefaultVideosFolder()
            : app->settings.outputFolder;

        if (app->settings.autoStartMenuShortcut) {
            std::wstring shortcutErr;
            EnsureStartMenuShortcut(false, shortcutErr);
        }
        RefreshStartMenuStatus(*app);

        app->recorder = std::make_unique<Recorder>();
        app->audioMonitor = std::make_unique<AudioMonitor>();
        CreateControls(*app);
        ApplyLoadedSettingsToUi(*app);
        app->uiReady = true;

        const HINSTANCE hInst = GetModuleHandleW(nullptr);
        app->trayIcon = static_cast<HICON>(LoadImageW(
            hInst, MAKEINTRESOURCEW(IDI_KAPTIV_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        if (!app->trayIcon) {
            app->trayIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_KAPTIV_ICON));
        }

        app->nid.cbSize = sizeof(NOTIFYICONDATAW);
        app->nid.hWnd = hwnd;
        app->nid.uID = ID_TRAY_ICON;
        app->nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        app->nid.uCallbackMessage = WM_APP_TRAY;
        app->nid.hIcon = app->trayIcon ? app->trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
        wcsncpy_s(app->nid.szTip, KAPTIV_APP_NAME_W L" " KAPTIV_VERSION_TAG L" - Hazır (Ctrl+Shift+R)", _TRUNCATE);
        Shell_NotifyIconW(NIM_ADD, &app->nid);

        RegisterHotKey(hwnd, ID_HOTKEY_TOGGLE_REC, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'R');
        RegisterHotKey(hwnd, ID_HOTKEY_TOGGLE_PAUSE, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'P');
        RegisterHotKey(hwnd, ID_HOTKEY_SCREENSHOT, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'S');

        SetTimer(hwnd, ID_TIMER_UI, 450, nullptr);
        SetTimer(hwnd, ID_TIMER_VU, 40, nullptr);
        UpdateUiState(*app);
        return 0;
    }

    case WM_SHOWWINDOW:
        if (app) {
            if (wParam) {
                if (!app->recorder->IsRecording() && !app->recorder->IsStopping()) {
                    app->audioMonitor->Start(
                        GetSelectedLoopbackId(*app),
                        GetSelectedMicId(*app),
                        GetSelectedSysGain(*app),
                        GetSelectedMicGain(*app));
                }
            } else {
                app->audioMonitor->Stop();
                app->vuSysState.Reset();
                app->vuMicState.Reset();
            }
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        if (app) {
            PaintMainWindow(*app);
            return 0;
        }
        break;

    case WM_MEASUREITEM:
        if (app && lParam != 0) {
            auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
            if (mis->CtlType == ODT_COMBOBOX) {
                mis->itemHeight = static_cast<UINT>(Scale(24, app->dpi));
                return TRUE;
            }
        }
        break;

    case WM_DRAWITEM:
        if (app && lParam != 0) {
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (dis->CtlType == ODT_COMBOBOX) {
                DrawModernComboItem(*app, dis);
                return TRUE;
            }
            if (dis->CtlID == IDC_VU_LOOPBACK) {
                DrawVuMeter(*app, dis, app->vuSysState, GetSelectedLoopbackId(*app) != kAudioDisabledId);
                return TRUE;
            }
            if (dis->CtlID == IDC_VU_MIC) {
                DrawVuMeter(*app, dis, app->vuMicState, GetSelectedMicId(*app) != kAudioDisabledId);
                return TRUE;
            }
            DrawOwnerDrawButton(*app, dis);
            return TRUE;
        }
        break;

    case WM_CTLCOLORSTATIC:
        if (app) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            if (ctrl == app->editFolder || ctrl == app->editReleaseNotes) {
                SetTextColor(hdc, kColTextPrimary);
                SetBkColor(hdc, kColInputBg);
                return reinterpret_cast<LRESULT>(app->brushInputBg);
            }
            SetTextColor(hdc, kColTextSecondary);
            SetBkColor(hdc, kColCardBg);
            return reinterpret_cast<LRESULT>(app->brushCardBg);
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (app) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, kColTextPrimary);
            SetBkColor(hdc, kColInputBg);
            return reinterpret_cast<LRESULT>(app->brushInputBg);
        }
        break;

    case WM_CTLCOLORBTN:
        if (app) {
            return reinterpret_cast<LRESULT>(app->brushWindowBg);
        }
        break;

    case WM_HOTKEY:
        if (!app) break;
        if (wParam == ID_HOTKEY_TOGGLE_REC) {
            ToggleRecording(*app);
        } else if (wParam == ID_HOTKEY_TOGGLE_PAUSE) {
            app->recorder->TogglePause();
            UpdateUiState(*app);
        } else if (wParam == ID_HOTKEY_SCREENSHOT) {
            TakeScreenshot(*app);
        }
        return 0;

    case WM_TIMER:
        if (!app) break;
        if (wParam == ID_TIMER_STOP_WATCHDOG) {
            KillTimer(hwnd, ID_TIMER_STOP_WATCHDOG);
            if (app->recorder->IsStopping()) {
                app->recorder->ForceResetStoppingState();
                if (!app->pendingStopMessage.empty()) {
                    const auto st = app->recorder->GetStats();
                    app->lastMessage = std::move(app->pendingStopMessage);
                    if (st.approxFileBytes > 0) {
                        app->lastMessage += L" (" + FormatFileSize(st.approxFileBytes) + L")";
                    }
                    app->lastMessage += L" [fMP4 korundu]";
                    app->pendingStopMessage.clear();
                }
                app->pulseOn = true;
                UpdateUiState(*app);
                RestartAudioPreview(*app);
            }
        } else if (wParam == ID_TIMER_UI) {
            if (app->screenshotNoticeUntil != 0 && GetTickCount64() >= app->screenshotNoticeUntil) {
                app->screenshotNoticeUntil = 0;
                app->screenshotNotice.clear();
                InvalidateRect(hwnd, &app->rcStatusCard, FALSE);
            }
            if (app->recorder->IsRecording() || app->recorder->IsStopping()) {
                app->pulseOn = !app->pulseOn;
                UpdateUiState(*app);
            }
        } else if (wParam == ID_TIMER_VU && IsWindowVisible(hwnd) && app->activeTab == ActiveTab::Record) {
            const bool rec = app->recorder->IsRecording();
            const float rawSys = rec ? app->recorder->GetLoopbackLevel() : app->audioMonitor->GetLoopbackLevel();
            const float rawMic = rec ? app->recorder->GetMicLevel() : app->audioMonitor->GetMicLevel();

            if (app->vuSysState.Step(rawSys)) {
                InvalidateRect(app->vuLoopback, nullptr, FALSE);
            }
            if (app->vuMicState.Step(rawMic)) {
                InvalidateRect(app->vuMic, nullptr, FALSE);
            }
        }
        return 0;

    case WM_APP_CAPTURE_CLOSED:
        if (app) {
            StopRecordingAsync(*app, true);
        }
        return 0;

    case WM_APP_STOP_FINISHED:
        if (app) {
            KillTimer(hwnd, ID_TIMER_STOP_WATCHDOG);
            if (!app->pendingStopMessage.empty()) {
                const auto st = app->recorder->GetStats();
                app->lastMessage = std::move(app->pendingStopMessage);
                if (st.approxFileBytes > 0) {
                    app->lastMessage += L" (" + FormatFileSize(st.approxFileBytes) + L")";
                }
                if (app->recorder->LastStopTimedOut()) {
                    app->lastMessage += L" [fMP4 korundu]";
                }
                app->pendingStopMessage.clear();
            }
            app->pulseOn = true;
            UpdateUiState(*app);
            RestartAudioPreview(*app);
        }
        return 0;

    case WM_APP_AUDIO_WARNING: {
        std::unique_ptr<std::wstring> warning(reinterpret_cast<std::wstring*>(lParam));
        if (app && warning) {
            app->audioWarning = *warning;
            UpdateUiState(*app);
            MessageBoxW(hwnd, app->audioWarning.c_str(), L"Kaptiv — Ses Cihazı Uyarısı", MB_ICONWARNING | MB_OK);
        }
        return 0;
    }

    case WM_APP_UPDATE_CHECK_DONE: {
        std::unique_ptr<UpdateCheckResult> res(reinterpret_cast<UpdateCheckResult*>(lParam));
        if (app && res) {
            app->updateBusy = false;
            if (!res->success) {
                app->updateAvailable = false;
                app->updateStatusText = L"Kontrol başarısız: " + res->errorMessage;
                app->updateStatusColor = kColTextWarning;
            } else if (res->updateAvailable) {
                app->updateAvailable = true;
                app->updateLatestTag = res->latestTag;
                app->updateDownloadUrl = res->downloadUrl;
                app->updateStatusText = L"Yeni sürüm mevcut: " + res->latestTag + L" — tek tıkla güncelleyebilirsiniz.";
                app->updateStatusColor = kColTextGreen;
                if (!res->releaseNotes.empty()) {
                    SetWindowTextW(app->editReleaseNotes, res->releaseNotes.c_str());
                }
            } else {
                app->updateAvailable = false;
                app->updateLatestTag = res->latestTag;
                app->updateDownloadUrl.clear();
                app->updateStatusText = L"Kaptiv güncel (" KAPTIV_VERSION_TAG L")";
                app->updateStatusColor = kColTextGreen;
                if (!res->releaseNotes.empty()) {
                    SetWindowTextW(app->editReleaseNotes, res->releaseNotes.c_str());
                }
            }
            UpdateUiState(*app);
        }
        return 0;
    }

    case WM_APP_UPDATE_PROGRESS:
        if (app && app->updateBusy) {
            const uint64_t dlKb = static_cast<uint64_t>(wParam);
            const uint64_t totKb = static_cast<uint64_t>(lParam);
            wchar_t buf[128]{};
            if (totKb > 0) {
                const uint64_t pct = std::min<uint64_t>(100, (dlKb * 100) / totKb);
                swprintf_s(buf, L"İndiriliyor... %%%llu (%llu KB / %llu KB)", pct, dlKb, totKb);
            } else {
                swprintf_s(buf, L"İndiriliyor... %llu KB", dlKb);
            }
            app->updateStatusText = buf;
            app->updateStatusColor = kColTextBlue;
            if (app->activeTab == ActiveTab::Updates) {
                InvalidateRect(hwnd, &app->rcCardUpdate, FALSE);
            }
        }
        return 0;

    case WM_APP_UPDATE_INSTALL_DONE: {
        std::unique_ptr<UpdateInstallResult> res(reinterpret_cast<UpdateInstallResult*>(lParam));
        if (app && res) {
            app->updateBusy = false;
            if (res->success) {
                app->updateStatusText = L"Güncelleme hazır, Kaptiv yeniden başlatılıyor...";
                app->updateStatusColor = kColTextGreen;
                UpdateUiState(*app);
                DestroyWindow(hwnd);
            } else {
                app->updateStatusText = L"Güncelleme başarısız: " + res->errorMessage;
                app->updateStatusColor = kColTextWarning;
                UpdateUiState(*app);
                MessageBoxW(hwnd, res->errorMessage.c_str(), L"Kaptiv — Güncelleme Hatası", MB_ICONERROR);
            }
        }
        return 0;
    }

    case WM_APP_TRAY:
        if (!app) break;
        if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            ShowTrayMenu(*app);
        }
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_MINIMIZE) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;

    case WM_COMMAND:
        if (!app) break;
        if (HIWORD(wParam) == CBN_DROPDOWN || HIWORD(wParam) == CBN_CLOSEUP) {
            if (lParam) {
                InvalidateRect(reinterpret_cast<HWND>(lParam), nullptr, FALSE);
            }
            return 0;
        }
        if (HIWORD(wParam) == CBN_SELCHANGE) {
            if (lParam) {
                InvalidateRect(reinterpret_cast<HWND>(lParam), nullptr, FALSE);
            }
            const int id = LOWORD(wParam);
            if (id == IDC_COMBO_SYS_GAIN || id == IDC_COMBO_MIC_GAIN) {
                ApplyLiveAudioGains(*app);
                PersistCurrentSettings(*app);
                return 0;
            }
            if (id == IDC_COMBO_LOOPBACK || id == IDC_COMBO_MIC) {
                app->vuSysState.Reset();
                app->vuMicState.Reset();
                InvalidateRect(app->vuLoopback, nullptr, FALSE);
                InvalidateRect(app->vuMic, nullptr, FALSE);
                RestartAudioPreview(*app);
                PersistCurrentSettings(*app);
                return 0;
            }
            if (id == IDC_COMBO_ENCODER) {
                if (app->recorder) {
                    app->recorder->SetPreferredEncoderMode(GetSelectedEncoderMode(*app));
                }
                PersistCurrentSettings(*app);
                InvalidateRect(hwnd, &app->rcStatusCard, FALSE);
                return 0;
            }
            if (id == IDC_COMBO_WEBCAM) {
                UpdateUiState(*app);
                PersistCurrentSettings(*app);
                return 0;
            }
            if (id == IDC_COMBO_SOURCE || id == IDC_COMBO_RES || id == IDC_COMBO_FPS ||
                id == IDC_COMBO_BITRATE || id == IDC_COMBO_WEBCAM_POS || id == IDC_COMBO_WEBCAM_SIZE)
            {
                PersistCurrentSettings(*app);
                return 0;
            }
        }
        switch (LOWORD(wParam)) {
        case IDC_TAB_RECORD:
            SwitchTab(*app, ActiveTab::Record);
            break;
        case IDC_TAB_UPDATES:
            SwitchTab(*app, ActiveTab::Updates);
            break;
        case IDC_BTN_CHECK_UPDATE:
            StartUpdateCheckAsync(*app);
            break;
        case IDC_BTN_INSTALL_UPDATE:
            StartUpdateInstallAsync(*app);
            break;
        case IDC_BTN_ADD_STARTMENU: {
            std::wstring err;
            if (SUCCEEDED(EnsureStartMenuShortcut(true, err))) {
                app->settings.autoStartMenuShortcut = true;
                PersistCurrentSettings(*app);
                RefreshStartMenuStatus(*app);
                UpdateUiState(*app);
                MessageBoxW(hwnd, L"Kaptiv kısayolu Başlat Menüsüne eklendi.", L"Kaptiv", MB_ICONINFORMATION);
            } else {
                MessageBoxW(hwnd, err.c_str(), L"Kaptiv — Kısayol Hatası", MB_ICONERROR);
            }
            break;
        }
        case IDC_BTN_REFRESH: {
            const std::wstring prevLb = GetSelectedLoopbackId(*app);
            const std::wstring prevMic = GetSelectedMicId(*app);
            const std::wstring prevCam = GetSelectedWebcamId(*app);
            PopulateSources(*app);
            PopulateWebcams(*app);
            PopulateAudioDevices(*app);
            for (size_t i = 0; i < app->webcamDevices.size(); ++i) {
                if (app->webcamDevices[i].id == prevCam) {
                    SendMessageW(app->cbWebcam, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
                    break;
                }
            }
            SelectComboByDeviceId(app->cbLoopback, app->loopbackDevices, prevLb);
            SelectComboByDeviceId(app->cbMic, app->micDevices, prevMic);
            UpdateUiState(*app);
            RestartAudioPreview(*app);
            break;
        }
        case IDC_BTN_BROWSE: {
            auto folder = BrowseForFolder(hwnd);
            if (!folder.empty()) {
                app->outputFolder = std::move(folder);
                SetWindowTextW(app->editFolder, app->outputFolder.c_str());
                PersistCurrentSettings(*app);
            }
            break;
        }
        case IDC_BTN_SCREENSHOT:
        case IDM_TRAY_SCREENSHOT:
            TakeScreenshot(*app);
            break;
        case IDC_BTN_OPEN_FOLDER:
        case IDM_TRAY_OPEN_FOLDER:
            OpenRecordingsFolder(*app);
            break;
        case IDC_BTN_START_STOP:
        case IDM_TRAY_REC:
            ToggleRecording(*app);
            break;
        case IDC_BTN_PAUSE:
        case IDM_TRAY_PAUSE:
            app->recorder->TogglePause();
            UpdateUiState(*app);
            break;
        case IDC_BTN_TRAY:
            ShowWindow(hwnd, SW_HIDE);
            break;
        case IDM_TRAY_SHOW:
            if (IsWindowVisible(hwnd)) {
                ShowWindow(hwnd, SW_HIDE);
            } else {
                ShowWindow(hwnd, SW_SHOW);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            break;
        case IDM_TRAY_EXIT:
            DestroyWindow(hwnd);
            break;
        }
        return 0;

    case WM_DESTROY:
        if (app) {
            PersistCurrentSettings(*app);
            KillTimer(hwnd, ID_TIMER_UI);
            KillTimer(hwnd, ID_TIMER_VU);
            KillTimer(hwnd, ID_TIMER_STOP_WATCHDOG);
            UnregisterHotKey(hwnd, ID_HOTKEY_TOGGLE_REC);
            UnregisterHotKey(hwnd, ID_HOTKEY_TOGGLE_PAUSE);
            UnregisterHotKey(hwnd, ID_HOTKEY_SCREENSHOT);
            if (app->updateThread.joinable()) {
                app->updateThread.join();
            }
            if (app->audioMonitor) {
                app->audioMonitor->Stop();
                app->audioMonitor.reset();
            }
            if (app->recorder) {
                app->recorder->Stop();
                app->recorder.reset();
            }
            Shell_NotifyIconW(NIM_DELETE, &app->nid);
            if (app->trayIcon) {
                DestroyIcon(app->trayIcon);
                app->trayIcon = nullptr;
            }

            auto delObj = [](HGDIOBJ& obj) {
                if (obj) { DeleteObject(obj); obj = nullptr; }
            };
            HGDIOBJ objs[] = {
                app->fontRegular, app->fontSemiBold, app->fontTitle,
                app->fontSection, app->fontSmall,
                app->brushWindowBg, app->brushCardBg, app->brushInputBg
            };
            for (HGDIOBJ& o : objs) {
                delObj(o);
            }
            app->fontRegular = app->fontSemiBold = app->fontTitle = nullptr;
            app->fontSection = app->fontSmall = nullptr;
            app->brushWindowBg = app->brushCardBg = app->brushInputBg = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    Gdiplus::GdiplusStartupInput gdiplusInput{};
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr);

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    HICON bigIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_KAPTIV_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON smallIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_KAPTIV_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClassName;
    wc.hIcon = bigIcon ? bigIcon : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = smallIcon ? smallIcon : wc.hIcon;
    RegisterClassExW(&wc);

    AppState app{};
    app.settings = LoadSettings(GetDefaultVideosFolder());

    const UINT sysDpi = GetDpiForSystem();
    RECT rc{ 0, 0, Scale(kWinW, sysDpi), Scale(kWinH, sysDpi) };
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, sysDpi);

    int posX = CW_USEDEFAULT;
    int posY = CW_USEDEFAULT;
    if (app.settings.windowX != CW_USEDEFAULT && app.settings.windowY != CW_USEDEFAULT) {
        POINT pt{ app.settings.windowX + 40, app.settings.windowY + 40 };
        if (MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) != nullptr) {
            posX = app.settings.windowX;
            posY = app.settings.windowY;
        }
    }

    HWND hwnd = CreateWindowExW(
        0, kWindowClassName, KAPTIV_APP_NAME_W L" " KAPTIV_VERSION_TAG, style,
        posX, posY, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, &app);

    if (!hwnd) {
        Gdiplus::GdiplusShutdown(gdiplusToken);
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    Gdiplus::GdiplusShutdown(gdiplusToken);
    return static_cast<int>(msg.wParam);
}
