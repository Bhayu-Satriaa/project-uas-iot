# Panduan Demo (jalur cepat)

Tujuan demo: bicara → terjemahan diucapkan **di speaker Bluetooth dan speaker breadboard**.

## 1. Nyalakan semuanya

```bash
cd "/mnt/d/Politani/Semester 3/IoT/Proyek Speaker Penerjemah"
./jalankan.sh              # server + tunnel, cetak URL
```

Kalau URL tunnel berubah, firmware harus di-flash ulang:

```bash
./jalankan.sh --flash
```

Cek cepat:

```bash
curl -s localhost:8001/sehat        # {"status":"ok",...}
curl -s localhost:8001/terbaru      # entri terakhir
```

## 2. Pasang speaker

- **Bluetooth**: pair speaker ke laptop (Settings → Bluetooth) atau buka halaman web di HP yang sudah tersambung ke speaker BT.
- **Breadboard**: alat cukup menyala dan tersambung WiFi. Ia memantau `/terbaru` tiap 2 detik dan memutar hasil baru.

## 3. Jalankan demo

1. Buka `https://<url-tunnel>/alat`
2. Tahan tombol **"Tahan untuk bicara"**, ucapkan satu kalimat, lepas
3. Kartu **Kabar proses** bergerak: `WEB` → mengenali suara → menerjemahkan → membuat suara → selesai (±3-4 detik)
4. Suara keluar di speaker Bluetooth (browser) dan speaker breadboard (alat)
5. Untuk sisi perangkat: tekan **tombol PTT fisik** — hasilnya muncul juga di daftar **Masuk terakhir** berlabel `ALAT`

## 4. Kalau bermasalah

| Gejala | Cek |
|---|---|
| Kartu tetap "SIAP" saat rekam dari web | izin mikrofon browser; halaman harus `localhost` atau `https` |
| Baris "ditolak" + "suara tidak jelas" | bicara lebih dekat/tegas; mic laptop lebih baik daripada mic alat |
| Speaker breadboard diam | alat tidak tersambung WiFi atau tunnel mati (`./jalankan.sh`), lalu flash ulang bila URL berubah |
| Suara Bluetooth tidak keluar | speaker belum ter-pair atau output audio OS masih ke speaker internal |
| Semua diam | `systemctl --user status terjemah-server`, lalu `./jalankan.sh` |

## 5. Angka acuan (terukur)

- STT Gemini Transcribe: 0,4-1,0 s
- Terjemah `spacehost/gpt-5.4-nano`: 1,2-2,0 s
- TTS Google: 0,5-1,3 s (Gemini TTS 3,5 s bila `TTS_GEMINI=1`)
- Total dari web: **2,4-3,9 s**; dari alat: 3,0-3,9 s (Gemini) atau 9-16 s (Whisper bila kuota Gemini habis)
