# Kaptiv

![Sürüm](https://img.shields.io/badge/S%C3%BCr%C3%BCm-v1.0.7-3B82F6?style=flat-square)
![Platform](https://img.shields.io/badge/Platform-Windows%20x64-0F1115?style=flat-square)
![Boyut](https://img.shields.io/badge/Boyut-409.5%20KB%20(%2FMT)-22C55E?style=flat-square)
![Bağımlılık](https://img.shields.io/badge/Harici%20DLL-0-EF4444?style=flat-square)

Windows (64-bit) için saf **C++17**, **Win32/GDI+**, **Direct3D 11 / WGC**, **WASAPI** ve **Media Foundation** ile sıfırdan geliştirilmiş; sıfır harici bağımlılıklı, ultra hafif ve donanım hızlandırmalı ekran kaydedici. *(Eski adı: WinShot)*

- **Resmi Web Sitesi:** https://kaptiv-app.netlify.app/
- **Doğrudan İndirme:** https://kaptiv-app.netlify.app/download.html
- **GitHub Releases:** https://github.com/narqalreal-2/Kaptiv/releases/latest

## 🎬 Tanıtım Videosu (1080p 60 FPS)

[![Kaptiv v1.0.7 Tanıtım Videosunu İzle](website/assets/kaptiv_promo_readme.png)](https://kaptiv-app.netlify.app/#demo)

▶ **Doğrudan izle / indir:** [Web Sitesinde İzle (`kaptiv-app.netlify.app/#demo`)](https://kaptiv-app.netlify.app/#demo) · [Doğrudan MP4 (1080p 60 FPS)](https://kaptiv-app.netlify.app/assets/kaptiv_promo_v1.0.7.mp4)

## Temel Özellikler
- **Zero-Copy GPU Hattı & Tek Tüketicili Yazıcı Kuyruğu:** WGC (Monitör / Pencere) → D3D11 `VideoProcessor` (NV12) → NVENC / QuickSync / AMF veya `Microsoft H.264` (Yazılım). Monotonik QPC PTS ile donmasız 60/120 FPS kayıt.
- **Native Webcam Katmanı (PiP):** Harici kütüphanesiz Media Foundation (`IMFSourceReader`) + ön-derlenmiş D3D11 yuvarlatılmış shader ile 4 köşe, 3 boyut (`%15 / %20 / %25`) desteği; kamera kapalıyken sıfır RAM/LED tüketimi.
- **Çökme Korumalı fMP4:** Fragmented MP4 (`FMPEG4`) çıktısı (`Kaptiv_YYYYMMDD_HHMMSS.mp4`) ile elektrik kesintisi veya çökmede dahi oynatılabilir kayıt.
- **Tek Tıkla PNG Ekran Görüntüsü:** Global `Ctrl+Shift+S` kısayolu ve butonla kayıpsız `Kaptiv_YYYYMMDD_HHMMSS.png` kaydı + Windows panosuna (`CF_BITMAP`) otomatik kopyalama.
- **Canlı VU Metreler & Kazanç:** Sistem sesi (WASAPI Loopback) ve mikrofon için ayrı canlı ses çubukları, `%50–%300` canlı kazanç (mikrofon varsayılan `%200 / +6 dB`) ve `tanh` Soft Limiter.
- **Kalıcı Ayarlar (`kaptiv.ini`):** Klasör, kodlayıcı, kamera/konum/boyut, ses/kazanç, FPS, bitrate, kaynak türü ve pencere konumu yerleşik Windows INI API'leriyle otomatik saklanır.
- **Tam Taşınabilir (`/MT`) & Dahili Güncelleyici:** `VCRUNTIME140.dll` / `MSVCP140.dll` gerektirmez; Başlat Menüsüne (`Kaptiv.lnk`) otomatik kısayol ekler ve WinHTTP ile GitHub Releases üzerinden kendini günceller.

## Derleme (Windows x64 — MSVC + Windows 10 SDK 10.0.19041.0+)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

## Sürüm Politikası
Merkezi sürüm yönetimi ve her yeni sürümde güncellenecek noktalar için [VERSIONING.md](VERSIONING.md) dosyasına bakın.
