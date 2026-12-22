# Kaptiv

Windows 10 (64-bit) için saf **C++17**, **Win32/GDI+**, **Direct3D 11 / WGC**, **WASAPI** ve **Media Foundation** ile sıfırdan geliştirilmiş; sıfır harici bağımlılıklı, ultra hafif ve donanım hızlandırmalı ekran kaydedici. *(Eski adı: WinShot)*

- **Resmi Web Sitesi:** https://kaptiv-app.netlify.app/
- **Doğrudan İndirme:** https://kaptiv-app.netlify.app/download.html

## Temel Özellikler
- **Zero-Copy GPU Hattı:** WGC (Monitör / Pencere) → D3D11 `VideoProcessor` (NV12) → NVENC / Intel QuickSync / AMD AMF H.264.
- **Çökme Korumalı fMP4:** Fragmented MP4 (`FMPEG4`) çıktısı (`Kaptiv_YYYYMMDD_HHMMSS.mp4`) ile elektrik kesintisi veya çökmede dahi oynatılabilir kayıt.
- **Tek Tıkla PNG Ekran Görüntüsü:** Global `Ctrl+Shift+S` kısayolu ve butonla kayıpsız `Kaptiv_YYYYMMDD_HHMMSS.png` kaydı + Windows panosuna (`CF_BITMAP`) otomatik kopyalama.
- **Canlı VU Metreler & Kazanç:** Sistem sesi (WASAPI Loopback) ve mikrofon için ayrı canlı ses çubukları, `%50–%300` canlı kazanç (mikrofon varsayılan `%200 / +6 dB`) ve `tanh` Soft Limiter.
- **Kalıcı Ayarlar (`kaptiv.ini`):** Klasör, ses/kazanç, FPS, bitrate, kaynak türü ve pencere konumu yerleşik Windows INI API'leriyle otomatik saklanır.
- **Tam Taşınabilir (`/MT`) & Dahili Güncelleyici:** `VCRUNTIME140.dll` / `MSVCP140.dll` gerektirmez; Başlat Menüsüne (`Kaptiv.lnk`) otomatik kısayol ekler ve WinHTTP ile GitHub Releases üzerinden kendini günceller.

## Derleme (Windows 10 x64 — MSVC + Windows 10 SDK 10.0.19041.0+)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

## Sürüm Politikası
Merkezi sürüm yönetimi ve her yeni sürümde güncellenecek noktalar için [VERSIONING.md](VERSIONING.md) dosyasına bakın.
