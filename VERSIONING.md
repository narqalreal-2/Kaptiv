# WinShot Sürüm Yönetimi Kuralı

WinShot, **Anlamsal Sürümleme (SemVer: `MAJOR.MINOR.PATCH`)** kullanır.

- **Tek Merkezi Kaynak:** `src/version.hpp`
  - `WINSHOT_VERSION_MAJOR`, `WINSHOT_VERSION_MINOR`, `WINSHOT_VERSION_PATCH`
  - `WINSHOT_VERSION_STRING`, `WINSHOT_VERSION_WSTRING`, `WINSHOT_VERSION_TAG`
- **Otomatik Senkronize Olanlar:**
  - `winshot.rc` (`FILEVERSION`, `PRODUCTVERSION`, `StringFileInfo`) doğrudan `src/version.hpp` dosyasını `#include` eder.
  - `src/main.cpp` (pencere başlığı, üst şerit, sistem tepsisi ipucu, durum çubuğu) doğrudan `src/version.hpp` sabitlerini kullanır.

## Yeni Sürüm Yayınlama Kontrol Listesi (`v1.0.1` → `v1.0.2` → `v1.0.3` ...)
1. Her küçük düzeltme veya iyileştirmede `PATCH` değerini `+1` artırın (`src/version.hpp`).
2. Aynı sürüm numarasını `CMakeLists.txt` (`project(winshot VERSION ...)`), `app.manifest` ve `installer/WinShot.iss` dosyalarında eşitleyin.
3. Önceki `website/downloads/winshot.exe` dosyasını `website/downloads/archive/winshot-vX.Y.Z.exe` olarak arşivleyin.
4. `cmake --build build --config Release --parallel` ile yeni `winshot.exe` dosyasını derleyin ve `SHA-256` özetini alın.
5. `website/downloads/winshot.exe`, `website/downloads/archive/winshot-vX.Y.Z.exe`, `website/download.html`, `website/index.html` ve `website/changelog.html` dosyalarını güncelleyip Netlify'a yayınlayın.
6. GitHub'a commit/push yapın ve `vX.Y.Z` etiketiyle yeni GitHub Release oluşturup `winshot.exe` dosyasını ekleyin.
