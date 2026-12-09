# Server Penerjemah - Smart Speaker (Tingkat 1: laptop + internet)

Sisi server dari project *Speaker Penerjemah Indonesia <-> Inggris*.
Bagian ini bisa diuji **tanpa board ESP32**: cukup laptop.

## Alur

```
(ESP32) audio WAV  ->  POST /terjemah?arah=id-en
                          |
                          +-- 1. pengenal suara (faster-whisper, lokal)   -> teks asli
                          +-- 2. terjemah (model lewat 9Router)           -> teks terjemahan
                          +-- 3. suara hasil (edge-tts lewat 9Router)     -> MP3
                          |
       MP3 (base64)  <-  balasan JSON
```

## Berkas

| Berkas | Kegunaan |
|---|---|
| `konfigurasi.py` | alamat & kunci gateway (dibaca dari lingkungan, **tidak** disimpan di berkas) |
| `pipeline.py` | tiga tahap: pengenal suara, terjemah, suara + pengukur waktu |
| `server_terjemah.py` | server HTTP untuk dipanggil ESP32 |
| `uji_pipeline.py` | uji dari terminal tanpa mikropon |
| `buat_sampel.py` | membuat audio contoh untuk uji pengenal suara |
| `riwayat.jsonl` | catatan percakapan (untuk dashboard) |
| `templates/monitor.html` | antarmuka web visualizer live (`/monitor`) |
| `templates/alat_virtual.html` | **alat virtual**: rekam dari mikrofon laptop lalu kirim ke `/terjemah` (`/alat`) |

## Cara pakai (Windows PowerShell / Linux)

### Menjalankan di Windows (Laptop Jian):
```powershell
cd "D:\Politani\Semester 3\IoT\Proyek Speaker Penerjemah\Server"

# 1. Jalankan server FastAPI
python server_terjemah.py

# 2. Buka alat virtual (uji tanpa ESP32) dan dashboard monitor:
#    http://localhost:8000/alat      <-- rekam mikrofon / uji teks
#    http://localhost:8000/monitor  <-- visualizer live

# 3. Uji cepat pipeline dari terminal terpisah:
python uji_pipeline.py --teks "Selamat pagi, berapa harga ini?" --arah id-en
```

### Opsi Portabel: Menjalankan Cloudflare Tunnel (Tanpa Kabel & Tanpa Masalah IP)
Agar ESP32 dapat memanggil server dari hotspot HP manapun tanpa repot mencari IP laptop:
```powershell
# Jalankan cloudflared tunnel gratis (quick tunnel)
cloudflared tunnel --url http://localhost:8000
# Salin domain *.trycloudflare.com yang muncul ke variabel SERVER di main.cpp
```

## Pengenal suara (STT) - faster-whisper

Tahap STT memakai pengenal suara lokal **faster-whisper**. Server harus dijalankan dengan
Python yang punya paket ini.

### Di Mint/WSL (sudah terpasang di mesin Jian)

```bash
python3 -m venv ~/venv-terjemah
~/venv-terjemah/bin/pip install -r <(printf 'fastapi\nuvicorn\nrequests\nfaster-whisper\nav\n')
PORT=8001 ~/venv-terjemah/bin/python server_terjemah.py
```

Model `small` (~464 MB) terunduh otomatis ke `~/.cache/huggingface` saat permintaan pertama.

### Di Windows

```powershell
pip install faster-whisper av fastapi uvicorn requests
```

Ukuran model diatur di `konfigurasi.py` (`MODEL_STT`):

| Model | Waktu STT (kalimat 2-3 detik) | Akurasi |
|---|---|---|
| `base` | 1,6 - 1,7 s | kurang: "Selamat pagi" -> "Selama pagi", "Saya mau" -> "Sayamau" |
| `small` | 4,3 - 4,8 s | akurat (8/8 sampel benar) |

Model dimuat sekali di awal (di-cache), tidak lagi tiap permintaan. `cpu_threads=4` terukur
paling cepat di Ryzen 5 5500U (2,5 s vs 3,2 s di 12 thread).

### Port

Port bawaan 8000, bisa diubah: `PORT=8001 python server_terjemah.py`.
**8000 sering dipakai `php artisan serve`** (PHP di Windows) — gejalanya `address already in
use` atau yang menjawab malah halaman 404 Laravel.

## Pengaturan

| Variabel | Bawaan | Keterangan |
|---|---|---|
| `GATEWAY_URL` | `http://<ip-host-windows>:20128` | alamat 9Router |
| `GATEWAY_KEY` | dari `~/.hermes/.env` | kunci gateway |
| `MODEL_TERJEMAH` | `Aivokey/deepseek-v4.1-flash` | model `cmc/...` sudah tidak ada di gateway (503) |
| `SUARA_ID` / `SUARA_EN` | `id-ID-GadisNeural` / `en-US-AriaNeural` | suara edge-tts |
| `MODEL_STT` | `small` | ukuran model whisper lokal |

## Hasil uji (12 Nov 2026, dari laptop Jian)

| Arah | Kalimat | Hasil | Terjemah | Suara | Total |
|---|---|---|---|---|---|
| id-en | Selamat pagi, berapa harga ini? | Good morning, how much is this? | 1,99 s | 1,75 s | **3,74 s** |
| en-id | Good morning, how much is this? | Selamat pagi, berapa harga ini? | 1,61 s | 1,33 s | **2,94 s** |

Tambahan waktu pengenal suara lokal (perkiraan 1 - 3 detik per kalimat pendek) dan waktu
kirim audio dari alat (0,1 - 0,3 detik) = total di alat sekitar **4 - 8 detik** per kalimat.

### Uji ulang 9 Des 2026 (server Mint, teks, lewat `/alat`)

| Arah | Kalimat | Hasil | Terjemah | Suara | Total |
|---|---|---|---|---|---|
| id-en | Berapa harga satu porsi nasi goreng? | How much one portion fried rice? | 4,01 s | 2,56 s | 6,57 s (panggilan dingin) |
| id-en | Selamat pagi, berapa harga ini? | Good morning, how much is this? | 0,28 s | 0,67 s | **0,95 s** (hangat) |
| en-id | Where is the nearest parking area? | Di mana area parkir terdekat? | 2,98 s | 0,94 s | 3,92 s |

Catatan: `format_untuk_alat` sekarang **wav** (paket `av` terpasang). Diperiksa dengan `av`:
`pcm_s16le`, 16 kHz, mono, 2,92 detik — persis yang ditulis firmware ke I2S.

### Uji suara penuh 9 Des 2026 (8 sampel, STT + terjemah + suara)

| Sampel | STT | Terjemah | Suara | Total | Hasil |
|---|---|---|---|---|---|
| frasa_id_1 | 5,85 s | 0,29 s | 0,52 s | 6,66 s | Selamat pagi, berapa harga ini? -> Good morning, how much is this? |
| frasa_id_2 | 6,14 s | 2,93 s | 3,37 s | 12,44 s | Bisa kurang sedikit, Pak? -> Could you make it a little less, Pat? |
| frasa_id_3 | 5,82 s | 2,15 s | 0,52 s | 8,49 s | Saya mau beli 2 kg -> I want to buy 2 kg |
| frasa_id_4 | 6,13 s | 2,07 s | 0,84 s | 9,04 s | Dimana tempat parkir terdekat? -> Where nearest parking? |
| frasa_id_5 | 5,94 s | 1,89 s | 2,41 s | 10,24 s | Terima kasih banyak. Sampai jumpa. -> Thank you very much. See you. |
| frasa_en_1 | 7,18 s | 2,21 s | 3,33 s | 12,72 s | Good morning, how much is this? -> Selamat pagi, berapa harganya? |
| frasa_en_2 | 6,33 s | 2,95 s | 2,92 s | 12,20 s | Can you give me a better price? -> Bisa kasih harga lebih baik? |
| frasa_en_3 | 5,75 s | 1,91 s | 0,64 s | 8,30 s | Where is the nearest parking area? -> Di mana area parkir terdekat? |

Angka di atas **sebelum** perbaikan cache model + `cpu_threads=4`. Sesudahnya STT turun ke
**4,3 - 4,8 s** dan total ke **5,2 - 6,9 s** per kalimat. Arah bahasa terdeteksi benar 8/8.
Akurasi STT 8/8 benar, kecuali "Pak" terbaca "Pat" (nama diri, bukan salah terjemah).

## Catatan penting

- Laptop harus menyala dan berada di jaringan yang sama dengan alat (WiFi rumah atau hotspot HP).
- Terjemah & suara hasil memakai layanan **online** lewat 9Router - butuh internet.
- Yang bisa lepas dari internet hanya tahap pengenal suara (karena dijalankan lokal).
- WiFi dan Bluetooth tidak dipakai bersamaan: mode terjemah (WiFi) dan mode musik (Bluetooth) dipisah.
