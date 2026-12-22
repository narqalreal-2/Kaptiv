#pragma once

// WinShot Merkezi Sürüm Tanımı (Tek Kaynak)
// Sürüm Artırma Kuralı (SemVer):
//   - Her hata düzeltmesi / küçük iyileştirme: PATCH +1 (v1.0.1 -> v1.0.2 -> v1.0.3 ...)
//   - Geriye uyumlu yeni özellik:             MINOR +1 (v1.1.0)
//   - Büyük mimari değişiklik:                MAJOR +1 (v2.0.0)
// Not: CMakeLists.txt, winshot.rc, app.manifest, web sitesi ve GitHub etiketleri
// her zaman bu sürüm numarasıyla birebir senkron tutulur.

#define WINSHOT_VERSION_MAJOR 1
#define WINSHOT_VERSION_MINOR 0
#define WINSHOT_VERSION_PATCH 2

#define WINSHOT_VERSION_STRING  "1.0.2"
#define WINSHOT_VERSION_WSTRING L"1.0.2"
#define WINSHOT_VERSION_TAG     L"v1.0.2"
#define WINSHOT_APP_NAME_W      L"WinShot"

#define IDI_WINSHOT_ICON        101
