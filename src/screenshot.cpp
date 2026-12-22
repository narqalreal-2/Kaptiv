#include "screenshot.hpp"

#include <dwmapi.h>
#include <shlobj.h>
#include <objidl.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace Gdiplus {
    using std::min;
    using std::max;
}
#pragma warning(push)
#pragma warning(disable : 4458)
#include <gdiplus.h>
#pragma warning(pop)

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

namespace winshot {

namespace {

bool GetPngEncoderClsid(CLSID& outClsid) {
    UINT num = 0;
    UINT size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
        return false;
    }

    std::vector<BYTE> buffer(size);
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(num, size, codecs) != Gdiplus::Ok) {
        return false;
    }

    for (UINT i = 0; i < num; ++i) {
        if (codecs[i].MimeType && wcscmp(codecs[i].MimeType, L"image/png") == 0) {
            outClsid = codecs[i].Clsid;
            return true;
        }
    }
    return false;
}

bool CopyDcToClipboard(HWND owner, HDC srcDc, int width, int height) {
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;

    HDC dstDc = CreateCompatibleDC(screenDc);
    HBITMAP hClipBmp = CreateCompatibleBitmap(screenDc, width, height);
    ReleaseDC(nullptr, screenDc);

    if (!dstDc || !hClipBmp) {
        if (hClipBmp) DeleteObject(hClipBmp);
        if (dstDc) DeleteDC(dstDc);
        return false;
    }

    HGDIOBJ old = SelectObject(dstDc, hClipBmp);
    BitBlt(dstDc, 0, 0, width, height, srcDc, 0, 0, SRCCOPY);
    SelectObject(dstDc, old);
    DeleteDC(dstDc);

    bool ok = false;
    if (OpenClipboard(owner)) {
        EmptyClipboard();
        if (SetClipboardData(CF_BITMAP, hClipBmp) != nullptr) {
            ok = true; // Sahiplik artık Windows panosunda
        }
        CloseClipboard();
    }

    if (!ok) {
        DeleteObject(hClipBmp);
    }
    return ok;
}

} // namespace

ScreenshotResult CaptureScreenshotPng(
    const CaptureSource& source,
    const std::wstring& outputFolder,
    HWND clipboardOwner)
{
    ScreenshotResult res{};

    RECT rc{};
    bool captureWindowDirect = false;

    if (source.type == CaptureSourceType::Window && source.window && IsWindow(source.window) && !IsIconic(source.window)) {
        if (FAILED(DwmGetWindowAttribute(source.window, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
            GetWindowRect(source.window, &rc);
        }
        captureWindowDirect = true;
    } else if (source.type == CaptureSourceType::Monitor && source.monitor) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(source.monitor, &mi)) {
            rc = mi.rcMonitor;
        }
    }

    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        // Yedek olarak birincil monitör
        rc.left = 0;
        rc.top = 0;
        rc.right = GetSystemMetrics(SM_CXSCREEN);
        rc.bottom = GetSystemMetrics(SM_CYSCREEN);
    }

    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        res.errorMessage = L"Geçersiz ekran görüntüsü boyutu.";
        return res;
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) {
        res.errorMessage = L"Ekran bağlamı (DC) alınamadı.";
        return res;
    }

    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        res.errorMessage = L"Bellek bağlamı (DC) oluşturulamadı.";
        return res;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // Top-down 32-bit BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP hDib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!hDib || !dibBits) {
        if (hDib) DeleteObject(hDib);
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        res.errorMessage = L"Görüntü tamponu oluşturulamadı.";
        return res;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, hDib);

    bool captured = false;
    if (captureWindowDirect) {
        // Donanım hızlandırmalı pencereleri doğru yakalamak için PW_RENDERFULLCONTENT
        RECT winRect{};
        GetWindowRect(source.window, &winRect);
        const int fullW = winRect.right - winRect.left;
        const int fullH = winRect.bottom - winRect.top;
        if (fullW == width && fullH == height) {
            captured = (PrintWindow(source.window, memDc, PW_RENDERFULLCONTENT) != FALSE);
        }
        if (!captured) {
            captured = (BitBlt(memDc, 0, 0, width, height, screenDc, rc.left, rc.top, SRCCOPY | CAPTUREBLT) != FALSE);
        }
    } else {
        captured = (BitBlt(memDc, 0, 0, width, height, screenDc, rc.left, rc.top, SRCCOPY | CAPTUREBLT) != FALSE);
    }

    ReleaseDC(nullptr, screenDc);

    if (!captured) {
        SelectObject(memDc, oldBmp);
        DeleteObject(hDib);
        DeleteDC(memDc);
        res.errorMessage = L"Ekran görüntüsü yakalanamadı.";
        return res;
    }

    // 1. Windows panosuna (CF_BITMAP) kopyala
    res.copiedToClipboard = CopyDcToClipboard(clipboardOwner, memDc, width, height);

    // 2. Kayıpsız PNG olarak kaydet (PixelFormat32bppRGB: şeffaf piksel hatasını önler)
    std::wstring dir = outputFolder;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    if (!dir.empty()) {
        SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t fileNameBuf[128]{};
    swprintf_s(fileNameBuf, L"WinShot_%04u%02u%02u_%02u%02u%02u.png",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    res.fileName = fileNameBuf;
    res.filePath = dir.empty() ? res.fileName : (dir + L"\\" + res.fileName);

    CLSID pngClsid{};
    if (!GetPngEncoderClsid(pngClsid)) {
        SelectObject(memDc, oldBmp);
        DeleteObject(hDib);
        DeleteDC(memDc);
        res.errorMessage = L"GDI+ PNG kodlayıcısı bulunamadı.";
        return res;
    }

    Gdiplus::Bitmap gdipBmp(width, height, width * 4, PixelFormat32bppRGB, static_cast<BYTE*>(dibBits));
    const Gdiplus::Status saveStatus = gdipBmp.Save(res.filePath.c_str(), &pngClsid, nullptr);

    SelectObject(memDc, oldBmp);
    DeleteObject(hDib);
    DeleteDC(memDc);

    if (saveStatus != Gdiplus::Ok) {
        res.errorMessage = L"PNG dosyası diske kaydedilemedi.";
        return res;
    }

    res.success = true;
    return res;
}

} // namespace winshot
