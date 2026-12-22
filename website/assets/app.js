// WinShot v1.0 — Minimal Etkileşimler (Mobil Menü, Canlı VU Maket, FAQ, SHA-256 Kopyalama)
(function () {
  "use strict";

  // 1. Mobil Navigasyon Menüsü
  const toggleBtn = document.getElementById("navToggle");
  const mobileMenu = document.getElementById("mobileMenu");
  if (toggleBtn && mobileMenu) {
    toggleBtn.addEventListener("click", () => {
      const open = mobileMenu.classList.toggle("open");
      toggleBtn.setAttribute("aria-expanded", String(open));
    });
  }

  // 2. Hafif Kaydırma Görünürlük Animasyonu
  const reveals = document.querySelectorAll(".reveal");
  if ("IntersectionObserver" in window && reveals.length > 0) {
    const observer = new IntersectionObserver(
      (entries) => {
        entries.forEach((entry) => {
          if (entry.isIntersecting) {
            entry.target.classList.add("visible");
            observer.unobserve(entry.target);
          }
        });
      },
      { threshold: 0.08 }
    );
    reveals.forEach((el) => observer.observe(el));
  } else {
    reveals.forEach((el) => el.classList.add("visible"));
  }

  // 3. Ana Sayfa Canlı WinShot Arayüz Maketi (VU Metreler + Süre + Boyut)
  const sysFill = document.getElementById("vuSysFill");
  const sysPeak = document.getElementById("vuSysPeak");
  const micFill = document.getElementById("vuMicFill");
  const micPeak = document.getElementById("vuMicPeak");
  const recBtn = document.getElementById("mockRecBtn");
  const pauseBtn = document.getElementById("mockPauseBtn");
  const statusDot = document.getElementById("mockStatusDot");
  const statusLine1 = document.getElementById("mockStatusLine1");
  const statusLine2 = document.getElementById("mockStatusLine2");

  if (sysFill && micFill && recBtn) {
    let recording = true;
    let seconds = 102; // 00:01:42
    let frames = 6120;
    let sysLevel = 46;
    let sysHold = 54;
    let micLevel = 62;
    let micHold = 74;
    let tick = 0;

    const pad = (n) => String(n).padStart(2, "0");

    const updateStatusText = () => {
      if (!recording) {
        statusDot.classList.add("ready");
        recBtn.classList.add("idle");
        recBtn.innerHTML = "Kaydı Başlat (Ctrl+Shift+R)";
        if (pauseBtn) pauseBtn.classList.add("disabled");
        statusLine1.textContent = "Hazır  ·  00:00:00  ·  NVIDIA H.264 Encoder MFT";
        statusLine2.textContent = "Kısayollar: Ctrl+Shift+R (Başlat/Durdur) · Ctrl+Shift+P (Duraklat)";
        return;
      }

      statusDot.classList.remove("ready");
      recBtn.classList.remove("idle");
      recBtn.innerHTML = '<span class="live-dot"></span>Kaydı Durdur (Ctrl+Shift+R)';
      if (pauseBtn) pauseBtn.classList.remove("disabled");

      const h = Math.floor(seconds / 3600);
      const m = Math.floor((seconds % 3600) / 60);
      const s = seconds % 60;
      const mb = (seconds * 1.48).toFixed(1);
      statusLine1.textContent =
        "KAYDEDİLİYOR  " + pad(h) + ":" + pad(m) + ":" + pad(s) +
        "  ·  " + mb + " MB  ·  Kare: " + frames;
      statusLine2.textContent = "Çıktı: C:\\Users\\Videos\\WinShot_2026-12-22_18-55-10.mp4";
    };

    recBtn.addEventListener("click", () => {
      recording = !recording;
      if (recording) {
        seconds = 1;
        frames = 60;
      }
      updateStatusText();
    });

    updateStatusText();

    // Canlı VU animasyonu (kayıt yokken de önizleme gibi çalışır)
    setInterval(() => {
      tick++;
      const t = tick * 0.28;
      const targetSys = Math.max(12, Math.min(82, 42 + Math.sin(t * 1.3) * 18 + (Math.random() * 20 - 8)));
      const targetMic = Math.max(16, Math.min(94, 54 + Math.sin(t * 2.1 + 1.4) * 22 + (Math.random() * 24 - 10)));

      sysLevel = targetSys > sysLevel ? targetSys : Math.max(targetSys, sysLevel - 4.5);
      micLevel = targetMic > micLevel ? targetMic : Math.max(targetMic, micLevel - 5.0);

      sysHold = sysLevel > sysHold ? sysLevel : Math.max(sysLevel, sysHold - 1.6);
      micHold = micLevel > micHold ? micLevel : Math.max(micLevel, micHold - 1.8);

      sysFill.style.width = sysLevel.toFixed(1) + "%";
      if (sysPeak) sysPeak.style.left = Math.min(98, sysHold).toFixed(1) + "%";

      micFill.style.width = micLevel.toFixed(1) + "%";
      if (micPeak) micPeak.style.left = Math.min(98, micHold).toFixed(1) + "%";

      if (recording && tick % 8 === 0) {
        seconds += 1;
        frames += 60;
        updateStatusText();
      }
    }, 125);
  }

  // 4. Sıkça Sorulan Sorular (Accordion)
  document.querySelectorAll(".faq-q").forEach((btn) => {
    btn.addEventListener("click", () => {
      const item = btn.closest(".faq-item");
      if (!item) return;
      const isOpen = item.classList.toggle("open");
      btn.setAttribute("aria-expanded", String(isOpen));
    });
  });

  // 5. SHA-256 Kopyalama Butonu
  const copyBtn = document.getElementById("copyShaBtn");
  const shaVal = document.getElementById("shaValue");
  if (copyBtn && shaVal) {
    copyBtn.addEventListener("click", () => {
      const text = shaVal.textContent.trim();
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard.writeText(text).then(() => {
          copyBtn.textContent = "Kopyalandı ✓";
          setTimeout(() => {
            copyBtn.textContent = "Kopyala";
          }, 1800);
        });
      }
    });
  }
})();
