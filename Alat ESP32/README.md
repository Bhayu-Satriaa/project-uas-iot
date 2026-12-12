# Alat Penerjemah Saku - ESP32 (versi sederhana)

Satu tombol, tanpa musik. **Tahan tombol → bicara → lepas → terjemahan diucapkan lewat speaker.**
Arah terjemahan ditentukan otomatis oleh server dari bahasa yang terdeteksi.

## Cara pakai

1. Nyalakan alat. LCD menampilkan `WiFi tersambung` dan `Tahan tombol`.
2. **Tahan** tombol, ucapkan satu kalimat pendek (maksimal 4 detik) — LED merah menyala.
3. **Lepas** tombol — LED mati, LCD menampilkan `Memproses...`.
4. Server menerjemahkan (2–5 detik), lalu alat **mengucapkan** hasilnya — LED hijau menyala.
5. LCD menampilkan teks asli (baris 1) dan terjemahan (baris 2).

## Pengkabelan

| Perangkat | Kaki perangkat | Pin ESP32 | Catatan |
|---|---|---|---|
| Mikrofon INMP441 | SCK | GPIO 32 | |
| | WS | GPIO 33 | |
| | SD | GPIO 34 | input-only, memang untuk data |
| | L/R | GND | mengunci ke kanal kiri |
| | VDD | **3V3** | **jangan VIN/5 V** — INMP441 maks 3,6 V |
| | GND | GND | |
| Amplifier MAX98357A | BCLK | GPIO 26 | |
| | LRC | GPIO 25 | |
| | DIN | GPIO 14 | rancangan Haikal (dulu 22) |
| | VIN | 5 V (VIN) | butuh 5 V dari booster |
| | GND | GND | |
| Tombol PTT | kaki 1 | GPIO 27 | `INPUT_PULLUP`, tanpa resistor |
| | kaki 2 | GND | |
| LED status (1 LED) | anoda | GPIO 13 | seri 220 Ω, katoda ke GND |
| Speaker 8Ω 3W | + / − | OUT+ / OUT− amp | langsung ke terminal amp |
| Baterai | 5 V | VIN | lewat TP4056 + booster |

Catatan: Standar pengujian proyek saat ini menggunakan **Mode Headless (#define PAKAI_LCD 0)** bebas konflik pin. Teks terjemahan & transkrip otomatis tersimpan di log server (`riwayat.jsonl`) dan live visualizer (`/monitor`).

## Pengaturan di kode (`src/main.cpp`)

Firmware menggunakan **`WiFiMulti`** sehingga alat otomatis tersambung ke Hotspot HP / WiFi kampus tanpa perlu di-flash ulang:

```cpp
// Daftar Access Point yang otomatis dicoba:
wifiMulti.addAP("Penerjemah_Hotspot", "12345678");
wifiMulti.addAP("Hotspot_Jian", "12345678");
wifiMulti.addAP("Hotspot_Haikal", "12345678");
wifiMulti.addAP("Politani_Samarinda_University", "");

// Alamat server (laptop / cloud tunnel)
const char *SERVER = "http://10.10.14.151:8000";
```

### Indikator Status Lampu LED:
- **LED Merah Berkedip Cepat (150ms):** Sedang memindai dan menyambung ke Hotspot WiFi portabel.
- **LED Hijau Berkedip 2x:** WiFi tersambung dengan sukses dan sistem siap merekam (*Ready*).
- **LED Merah Menyala Terus:** Sedang merekam suara saat tombol Push-to-Talk ditahan.
- **LED Hijau Menyala Terus:** Sedang memutar suara terjemahan dari speaker.

## Membangun & mengirim ke board

```bash
# dari Windows (PowerShell), di folder Alat ESP32
python -m platformio run                       # memeriksa build
python -m platformio run -t upload --upload-port COM7
python -m platformio device monitor --port COM7
```

Hasil build terakhir (dengan WiFiMulti): **SUCCESS** — RAM 14,3 % (46.772 B), Flash 70,2 % (920.261 B).

## Susunan saling bergantung

```
[alat] --rekam--> WAV --HTTP POST--> [laptop: server] --> pengenal suara --> terjemah --> suara
                                                                              |
[alat] <--- MP3/WAV (audio_url) <---- berkas suara <--------------------------+
```

- Suara hasil dikirim server sebagai **WAV PCM 16 kHz mono** supaya alat tidak perlu decoder MP3.
- Bila paket `av` belum terpasang di laptop, server mengirim MP3 (alat belum bisa memutarnya).
  Setelah `av` terpasang, `format_untuk_alat` berubah menjadi `wav` secara otomatis.

## Kebutuhan daya (sesuai rancangan)

| Bagian | Arus kira-kira |
|---|---|
| ESP32 + WiFi aktif | 150 mA |
| LCD (dengan lampu latar) | 25 mA |
| Amplifier saat memutar | 200–600 mA |
| **Rata-rata saat menganggur** | sekitar 175 mA |

Dengan power bank 10.000 mAh: perkiraan **lebih dari 15 jam** menganggur, atau
**4–8 jam** bila terus-menerus memutar suara. Baterai 1 sel 18650 (2.600 mAh) kurang lebih
seperempat dari angka itu.

## Urutan pengujian yang disarankan

1. Uji tanpa board dulu: `python3 uji_pipeline.py --teks "..."` di laptop (sudah berhasil).
2. Uji firmware tanpa audio: sambungkan hanya LCD — pastikan WiFi, tombol, dan tampilan jalan.
3. Uji mikrofon: rekam lalu lihat berapa lama dan berapa byte yang terekam di Serial Monitor.
4. Uji pemutaran: kirim audio contoh dari server, dengarkan melalui amplifier dan speaker.
5. Uji alur penuh: tekan-bicara → terjemahan diucapkan.

## Uji di simulator Wokwi (tanpa board fisik)

Berkas simulasi ada di folder ini: `diagram_native.json`, `wokwi.toml`, `platformio.ini`.

Cara menjalankan:
1. Buka folder `Alat ESP32` di VS Code / Antigravity yang punya ekstensi **Wokwi Simulator**.
2. Salin `diagram_native.json` menjadi `diagram.json`.
3. `F1` → **Wokwi: Start Simulator** (ekstensi akan membangun firmware lewat PlatformIO).

Yang bisa diuji tanpa hardware:
- Pola kedip LED status saat menyambung WiFi, siap, merekam, memproses, gagal
- Tombol push-to-talk (klik = tahan, klik lagi = lepas; tombol keyboard `T`)
- WiFiMulti (`Wokwi-GUEST`) dan panggilan HTTP ke server
- Tampilan Serial Monitor: durasi rekaman, teks asli, terjemahan, total detik

**Penting:** `wokwi-microphone` dan `wokwi-buzzer` bukan I2S. Jadi INMP441/MAX98357A
tidak tersimulasi — rekaman bisa saja kosong/derau dan pemutaran tidak keluar suara.
Untuk uji suara sungguhan, pakai alat fisik atau halaman `/alat` di server.

Server otomatis dipakai lewat `host.wokwi.internal:8000` bila SSID = `Wokwi-GUEST`, jadi
tidak perlu ubah `SERVER` saat pindah antara simulasi dan alat fisik. Pastikan server
dijalankan di laptop yang sama dengan simulator.

Catatan: `platformio.exe` di laptop Jian diblokir *Application Control policy* (WDAC), jadi
build dari Windows gagal. PlatformIO sudah dipasang di WSL (`~/venv-iot`) dan build berhasil:

```bash
cd "/mnt/d/Politani/Semester 3/IoT/Proyek Speaker Penerjemah/Alat ESP32"
~/venv-iot/bin/platformio run     # SUCCESS: RAM 14,3% (46.764 B), Flash 70,2% (920.257 B)
```
