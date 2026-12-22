# WinShot

Windows 10 (64-bit) için saf **C++17**, **Win32/GDI+**, **Direct3D 11 / WGC**, **WASAPI** ve **Media Foundation** ile sıfırdan geliştirilmiş; sıfır harici bağımlılıklı, ultra hafif ve donanım hızlandırmalı ekran kaydedici.

- **Resmi Web Sitesi:** https://winshot-app.netlify.app/
- **Doğrudan İndirme:** https://winshot-app.netlify.app/download.html

## Temel Özellikler
- **Zero-Copy GPU Hattı:** WGC (Monitör / Pencere) → D3D11 `VideoProcessor` (NV12) → NVENC / Intel QuickSync / AMD AMF H.264.
- **Çökme Korumalı fMP4:** Fragmented MP4 (`FMPEG4`) çıktısı ile elektrik kesintisi veya çökmede dahi oynatılabilir kayıt.
- **Canlı VU Metreler & Kazanç:** Sistem sesi (WASAPI Loopback) ve mikrofon için ayrı canlı ses çubukları, `%50–%300` canlı kazanç (mikrofon varsayılan `%200 / +6 dB`) ve `tanh` Soft Limiter.
- **Tam Taşınabilir (`/MT`):** `VCRUNTIME140.dll` / `MSVCP140.dll` veya FFmpeg gerektirmez; tek `.exe`.
- **Global Kısayollar & Sistem Tepsisi:** `Ctrl+Shift+R` (Başlat/Durdur), `Ctrl+Shift+P` (Duraklat/Devam Et).

## Derleme (Windows 10 x64 — MSVC + Windows 10 SDK 10.0.19041.0+)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

## Sürüm Politikası
Merkezi sürüm yönetimi ve her yeni sürümde güncellenecek noktalar için [VERSIONING.md](VERSIONING.md) dosyasına bakın.
