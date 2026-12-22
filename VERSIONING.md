# Kaptiv Sürüm Yönetimi Kuralı

Kaptiv, **Anlamsal Sürümleme (SemVer: `MAJOR.MINOR.PATCH`)** kullanır.

- **Tek Merkezi Kaynak:** `src/version.hpp`
  - `KAPTIV_VERSION_MAJOR`, `KAPTIV_VERSION_MINOR`, `KAPTIV_VERSION_PATCH`
  - `KAPTIV_VERSION_STRING`, `KAPTIV_VERSION_WSTRING`, `KAPTIV_VERSION_TAG`
- **Otomatik Senkronize Olanlar:**
  - `kaptiv.rc` (`FILEVERSION`, `PRODUCTVERSION`, `StringFileInfo`) doğrudan `src/version.hpp` dosyasını `#include` eder.
  - `src/main.cpp` (pencere başlığı, üst şerit, sistem tepsisi ipucu, durum çubuğu, Güncellemeler sekmesi) doğrudan `src/version.hpp` sabitlerini kullanır.

## Yeni Sürüm Yayınlama Kontrol Listesi (`v1.0.3` → `v1.0.4` → ...)
1. Her küçük düzeltme veya iyileştirmede `PATCH` değerini `+1` artırın (`src/version.hpp`).
2. Aynı sürüm numarasını `CMakeLists.txt` (`project(kaptiv VERSION ...)`), `app.manifest` ve `installer/Kaptiv.iss` dosyalarında eşitleyin.
3. `cmake --build build --config Release --parallel` ile yeni `kaptiv.exe` dosyasını derleyin ve `SHA-256` özetini alın.
4. `website/downloads/kaptiv.exe`, `website/downloads/archive/kaptiv-vX.Y.Z.exe`, `website/download.html`, `website/index.html`, `website/about.html` ve `website/changelog.html` dosyalarını güncelleyip Netlify'a yayınlayın.
5. GitHub'a (`narqalreal-2/Kaptiv`) commit/push yapın ve `vX.Y.Z` etiketiyle yeni GitHub Release oluşturup `kaptiv.exe` dosyasını ekleyin.
