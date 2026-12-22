#pragma once

// Kaptiv Merkezi Sürüm Tanımı (Tek Kaynak)
// Sürüm Artırma Kuralı (SemVer):
//   - Her hata düzeltmesi / küçük iyileştirme: PATCH +1 (v1.0.3 -> v1.0.4 -> ...)
//   - Geriye uyumlu yeni özellik:             MINOR +1 (v1.1.0)
//   - Büyük mimari değişiklik:                MAJOR +1 (v2.0.0)
// Not: CMakeLists.txt, kaptiv.rc, app.manifest, web sitesi ve GitHub etiketleri
// her zaman bu sürüm numarasıyla birebir senkron tutulur.

#define KAPTIV_VERSION_MAJOR 1
#define KAPTIV_VERSION_MINOR 0
#define KAPTIV_VERSION_PATCH 5

#define KAPTIV_VERSION_STRING  "1.0.5"
#define KAPTIV_VERSION_WSTRING L"1.0.5"
#define KAPTIV_VERSION_TAG     L"v1.0.5"
#define KAPTIV_APP_NAME_W      L"Kaptiv"

#define IDI_KAPTIV_ICON        101
