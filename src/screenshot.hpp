#pragma once

#include "common.hpp"
#include <string>

namespace winshot {

struct ScreenshotResult {
    bool success = false;
    bool copiedToClipboard = false;
    std::wstring filePath;
    std::wstring fileName;
    std::wstring errorMessage;
};

// Seçili monitör veya pencerenin kayıpsız PNG ekran görüntüsünü alır ve panoya (CF_BITMAP) kopyalar.
// Kayıt devam ederken de GDI/DWM üzerinden çakışmasız çalışır.
ScreenshotResult CaptureScreenshotPng(
    const CaptureSource& source,
    const std::wstring& outputFolder,
    HWND clipboardOwner);

} // namespace winshot
