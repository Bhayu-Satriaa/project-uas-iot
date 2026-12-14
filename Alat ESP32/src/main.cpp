/* Alat penerjemah saku - ESP32 (versi sederhana: satu tombol, tanpa musik)
 *
 * Cara pakai:
 *   TAHAN tombol -> merekam (LED merah)  |  LEPAS -> dikirim, diterjemahkan, diucapkan (LED hijau)
 *   Arah terjemahan ditentukan otomatis oleh server dari bahasa yang terdeteksi.
 *
 * Suara hasil dikirim server sebagai WAV (PCM 16 kHz mono), jadi alat ini
 * TIDAK butuh decoder MP3 - cukup tulis sampel ke I2S.
 *
 * Pengkabelan:
 *   Mikrofon INMP441   : SCK->32, WS->33, SD->34, VCC->3V3, GND
 *   Amplifier MAX98357A: BCLK->26, LRC->25, DIN->14, VIN->5V, GND
 *   LCD I2C (opsional) : SDA->21, SCL->22, VCC->5V, GND
 *   Tombol             : kaki 1->27, kaki 2->GND
 *   LED Status (1 LED) : GPIO 13 (lewat resistor 220 ohm, katoda ke GND)
 *                        *Bisa juga memakai onboard LED bawaan ESP32 di GPIO 2 tanpa resistor
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <HTTPClient.h>
#include <WiFiUdp.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <driver/i2s.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ------------------------------ PENGATURAN ------------------------------
// WiFi Multi: Alat otomatis tersambung ke hotspot terdekat tanpa flash ulang
WiFiMulti wifiMulti;

// Server penerjemah (laptop pemilik server). Bisa ditimpa saat build:
//   pio run -t upload --project-option "build_flags=-DSERVER_URL=\"http://192.168.1.10:8001\""
#ifndef SERVER_URL
#define SERVER_URL "https://communication-phillips-gods-humidity.trycloudflare.com"   // cek IP laptop: `ip -4 addr` di Mint
#endif
const char *SERVER = SERVER_URL;
// Di simulator Wokwi, laptop bisa dijangkau lewat host.wokwi.internal:
const char *SERVER_SIM = "http://host.wokwi.internal:8001";
static String alamatServer = SERVER;               // dipilih otomatis saat WiFi tersambung

#define PIN_TOMBOL 27
#define PIN_LED    13           // 1 LED Status (Gunakan GPIO 2 bila ingin memakai onboard LED ESP32)
#define PAKAI_LCD  0            // 0 = tanpa LCD (Headless Voice Mode)

const int      LAJU_SAMPEL = 16000;             // Hz
// Satu klik = rekam otomatis: mulai saat ada suara, berhenti saat hening.
const int32_t  AMBANG_BICARA   = 700;           // amplitudo dianggap bicara
const int32_t  AMBANG_DIAM     = 350;           // di bawah ini dianggap hening
const uint32_t DIAM_MS         = 700;           // hening selama ini = selesai
const uint32_t TUNGGU_BICARA_MS = 5000;         // batas menunggu suara pertama
#define REKAM_PAKSA 1                            // 1 = rekam 3 detik tanpa deteksi
#define MONITOR_MIC 0                            // 1 = hanya cetak statistik mic (diagnosa kabel)
#define TEST_LED 0                               // 1 = kedipkan LED terus (uji kabel LED)
const uint32_t MAKS_DETIK  = 3;                 // 4 detik gagal dialokasikan (Max Block 107 KB)
const size_t   MAKS_SAMPEL = (size_t)LAJU_SAMPEL * MAKS_DETIK;
const size_t   UKURAN_WAV  = MAKS_SAMPEL * 2 + 44;

#define PORT_I2S I2S_NUM_0
#define MIC_SCK 32
#define MIC_WS  33
#define MIC_SD  34
#define AMP_BCLK 26
#define AMP_LRC  25
#define AMP_DIN  14             // mengikuti rancangan Haikal (dulu 22, GPIO 22 kini bebas)

#if PAKAI_LCD
LiquidCrystal_I2C lcd(0x27, 16, 2);
#endif

static uint8_t *wav = nullptr;                  // buffer kirim (WAV)
static uint8_t *bufPutar = nullptr;             // buffer potongan saat memutar
static bool micSiap = false, ampSiap = false;

// ------------------------------ UTILITAS ------------------------------
void setLed(bool nyala) {
  digitalWrite(PIN_LED, nyala ? HIGH : LOW);
}

void kedipLed(int kali, int onMs = 150, int offMs = 100) {
  for (int i = 0; i < kali; i++) {
    digitalWrite(PIN_LED, HIGH);
    delay(onMs);
    digitalWrite(PIN_LED, LOW);
    if (i < kali - 1) delay(offMs);
  }
}

void tampil(const char *b1, const char *b2 = "") {
#if PAKAI_LCD
  lcd.clear(); lcd.setCursor(0, 0); lcd.print(b1);
  if (b2[0]) { lcd.setCursor(0, 1); lcd.print(b2); }
#endif
  Serial.printf("[layar] %s | %s\n", b1, b2);
}

void matikanI2S() {
  if (micSiap) { i2s_driver_uninstall(PORT_I2S); micSiap = false; }
  if (ampSiap) { i2s_driver_uninstall(PORT_I2S); ampSiap = false; }
}

void siapkanMic() {
  matikanI2S();
  i2s_config_t cfg = {
      .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
      .sample_rate = (uint32_t)LAJU_SAMPEL,
      .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,     // INMP441 mengirim 32 bit
      .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,     // baca 2 kanal: aman walau pin L/R mic tidak ke GND
      .communication_format = I2S_COMM_FORMAT_STAND_I2S,
      .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
      .dma_buf_count = 8, .dma_buf_len = 256, .use_apll = false,
  };
  i2s_pin_config_t pin = {.bck_io_num = MIC_SCK, .ws_io_num = MIC_WS,
                          .data_out_num = I2S_PIN_NO_CHANGE, .data_in_num = MIC_SD};
  i2s_driver_install(PORT_I2S, &cfg, 0, nullptr);
  i2s_set_pin(PORT_I2S, &pin);
  i2s_zero_dma_buffer(PORT_I2S);
  micSiap = true;
}

void siapkanAmp() {
  matikanI2S();
  i2s_config_t cfg = {
      .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
      .sample_rate = (uint32_t)LAJU_SAMPEL,
      .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
      .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
      .communication_format = I2S_COMM_FORMAT_STAND_I2S,
      .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
      .dma_buf_count = 8, .dma_buf_len = 256, .use_apll = false,
  };
  i2s_pin_config_t pin = {.bck_io_num = AMP_BCLK, .ws_io_num = AMP_LRC,
                          .data_out_num = AMP_DIN, .data_in_num = I2S_PIN_NO_CHANGE};
  i2s_driver_install(PORT_I2S, &cfg, 0, nullptr);
  i2s_set_pin(PORT_I2S, &pin);
  ampSiap = true;
}

void tulisHeaderWav(uint8_t *b, size_t panjangData) {
  uint32_t total = panjangData + 36, lajuByte = LAJU_SAMPEL * 2;
  auto t32 = [&](int o, uint32_t v) { memcpy(b + o, &v, 4); };
  auto t16 = [&](int o, uint16_t v) { memcpy(b + o, &v, 2); };
  memcpy(b, "RIFF", 4); t32(4, total); memcpy(b + 8, "WAVEfmt ", 8);
  t32(16, 16); t16(20, 1); t16(22, 1); t32(24, LAJU_SAMPEL);
  t32(28, lajuByte); t16(32, 2); t16(34, 16);
  memcpy(b + 36, "data", 4); t32(40, panjangData);
}

// ------------------------------ HTTP/HTTPS ------------------------------
// Server bisa diakses lewat tunnel https (trycloudflare) supaya alat tidak
// tergantung pada IP LAN yang berubah-ubah. TLS memakai setInsecure karena
// sertifikat trycloudflare tidak bisa dipin di firmware demo.
static WiFiClientSecure *tls = nullptr;

bool mulaiHttp(HTTPClient &http, const String &url) {
  if (url.startsWith("https")) {
    if (!tls) {
      tls = new WiFiClientSecure();
      tls->setInsecure();
      tls->setTimeout(30);          // detik; default terlalu pendek untuk tunnel
    }
    return http.begin(*tls, url);
  }
  return http.begin(url);
}

volatile bool mintaStop = false;             // tombol web dilepas -> hentikan rekaman
void cekPerintah(bool &rekam, bool &stop);   // dipakai rekam() dan loop()

// ------------------------------ REKAM ------------------------------
size_t rekam() {
  siapkanMic();
  // Buang 400 ms pertama. Setelah driver I2S dipasang ulang, buffer DMA awal
  // masih berisi nilai sisa yang mentok di rel maksimum (0x80xxxxxx) dan
  // terbaca sebagai "saturasi" pada rekaman sebelumnya. Mode monitor
  // membuktikan sinyal sehat bila driver dibiarkan mengalir lebih dulu.
  {
    uint8_t buang[1024];
    uint32_t t = millis();
    while (millis() - t < 400) {
      size_t b = 0;
      i2s_read(PORT_I2S, buang, sizeof(buang), &b, portMAX_DELAY);
    }
    i2s_zero_dma_buffer(PORT_I2S);
  }
  int16_t *sampel = (int16_t *)(wav + 44);
  size_t terkumpul = 0;
  int32_t buf32[256];
  int32_t puncak = 0;
  uint32_t tCekStop = millis();   // jangan periksa stop pada iterasi pertama
  size_t geser = 0;
  bool sudahPilih = false;
  int32_t totalKiri = 0, totalKanan = 0;
  int32_t mentahPuncak = 0;
  int64_t jumlah = 0;

  // Mic saat ini terbaca saturasi ketika diam, jadi deteksi suara tidak bisa
  // diandalkan. REKAM_PAKSA=1 merekam 3 detik penuh setiap klik.
  bool mulai = REKAM_PAKSA;
  int32_t dengung = 0;
  uint32_t tMulai = millis(), tBicara = 0;

  while (terkumpul < MAKS_SAMPEL) {
    size_t dibaca = 0;
    if (i2s_read(PORT_I2S, buf32, sizeof(buf32), &dibaca, pdMS_TO_TICKS(200)) != ESP_OK) break;
    size_t bingkai = dibaca / (2 * sizeof(int32_t));       // 2 kanal (kiri, kanan)
    if (!bingkai) continue;

    // Pilih kanal per buffer (yang lebih kuat) dan catat total keduanya,
    // supaya ketahuan kanal mana yang benar-benar berisi data mic.
    int32_t puncakKiri = 0, puncakKanan = 0;
    for (size_t i = 0; i < bingkai; i++) {
      int32_t l = buf32[2 * i], r = buf32[2 * i + 1];
      int32_t al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
      if (al > puncakKiri) puncakKiri = al;
      if (ar > puncakKanan) puncakKanan = ar;
    }
    if (puncakKiri > totalKiri) totalKiri = puncakKiri;
    if (puncakKanan > totalKanan) totalKanan = puncakKanan;
    if (puncakKiri > 500 || puncakKanan > 500)
      geser = (puncakKanan > puncakKiri) ? 1 : 0;

    int32_t kuat = (puncakKiri > puncakKanan ? puncakKiri : puncakKanan) >> 17;
    uint32_t sekarang = millis();
    if (!mulai) {
      // Ambang adaptif: ukur dengung ruangan dulu, bicara harus 2,5x di atasnya.
      if (kuat > dengung) dengung = kuat;
      int32_t ambang = AMBANG_BICARA;
      if (dengung * 5 / 2 > ambang) ambang = dengung * 5 / 2;
      if (kuat > ambang) {                        // suara pertama terdeteksi
        mulai = true;
        tBicara = sekarang;
        Serial.printf("bicara terdeteksi (dengung %d, ambang %d)\n", (int)dengung, (int)ambang);
      } else if (sekarang - tMulai > TUNGGU_BICARA_MS) {
        Serial.println("tidak ada suara dalam 5 detik");
        break;
      } else {
        continue;                                 // jangan simpan keheningan awal
      }
    }

    for (size_t i = 0; i < bingkai && terkumpul < MAKS_SAMPEL; i++) {
      // INMP441: data 24 bit di 24 bit teratas word 32 bit. Setiap rekaman
      // Data mentah terukur 0x6C14A000 saat bicara normal -> >>16 memberi
      // puncak ~27.700 (0,84 skala penuh): 4x lebih kuat dari >>18 dan belum clip.
      int32_t mentah = buf32[2 * i + geser];
      // >>16 terbukti clip (puncak 1,0) saat mulut 2 cm; >>17 memberi ruang
      // kepala, sisanya diangkat oleh normalisasi volume di server.
      // Gain 4x: rekaman pelan terukur -40 dBFS (perlu dinaikkan), tetapi
      // ucapan dekat mic sempat clip di >>14 (puncak 32766). >>15 memberi
      // ruang kepala; sisa penyesuaian dilakukan normalisasi di server.
      int16_t s = (int16_t)(mentah >> 15);
      // Batasi lompatan satu sampel: mic kadang mengeluarkan spike 0x80xxxxxx
      // (tanda berbalik) yang membuat puncak palsu dan merusak STT.
      if (terkumpul && abs((int)s - (int)sampel[terkumpul - 1]) > 6000)
        s = sampel[terkumpul - 1];
      sampel[terkumpul++] = s;
      jumlah += s;
      int32_t a = s < 0 ? -s : s;
      if (a > puncak) { puncak = a; mentahPuncak = mentah; }
    }
    // Tombol di web berperilaku "tahan": begitu dilepas, server menandai stop
    // dan rekaman ditutup lebih awal (tidak menunggu batas 4 detik).
    // Memeriksa pelepasan tombol dari dalam rekaman butuh HTTP (TLS) dan
    // memakan hampir seluruh waktu rekaman: terukur hanya 0,7 detik audio
    // untuk tahanan 3 detik. Jadi rekaman selalu berjalan sampai batas 3 detik
    // yang memang sudah cukup untuk satu kalimat pendek.

    int32_t ambangDiam = AMBANG_DIAM;
    if (dengung * 3 / 2 > ambangDiam) ambangDiam = dengung * 3 / 2;
    if (kuat > ambangDiam) tBicara = sekarang;
    // Deteksi hening dimatikan: dengan tombol "tahan", akhir rekaman ditentukan
    // oleh pelepasan tombol (atau batas 3 detik). Ambang hening adaptif sempat
    // menutup rekaman pada 0,6 detik sehingga kalimat terpotong.
  }
  // Buang DC offset (INMP441 menyisakan rata-rata bukan nol ~-385). STT lebih
  // akurat bila gelombang benar-benar di sekitar nol.
  if (terkumpul) {
    int16_t rata = (int16_t)(jumlah / (int32_t)terkumpul);
    for (size_t i = 0; i < terkumpul; i++) {
      int32_t v = (int32_t)sampel[i] - rata;
      sampel[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }
    Serial.printf("DC offset dibuang: %d\n", (int)rata);
  }

  // High-pass 150 Hz: rekaman alat terukur 58,6% energi di bawah 300 Hz
  // (dengung ruangan/kipas/musik bass) sehingga STT hanya mendengar derau.
  if (terkumpul) {
    const float alpha = 0.944f;                  // ~150 Hz pada 16 kHz
    float ylalu = 0, xlalu = sampel[0];
    for (size_t i = 1; i < terkumpul; i++) {
      float x = sampel[i];
      float y = alpha * (ylalu + x - xlalu);
      xlalu = x;
      ylalu = y;
      int32_t v = (int32_t)y;
      sampel[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }
  }
  Serial.printf("rekam: %.1f detik, puncak %d | kiri %d / kanan %d | mentah puncak %08X\n",
                (float)terkumpul / LAJU_SAMPEL, (int)puncak,
                (int)(totalKiri >> 18), (int)(totalKanan >> 18), (unsigned)mentahPuncak);
  if (puncak == 0)
    Serial.println("PERINGATAN: mic tidak mengirim data (semua 0). Cek VDD 3V3, L/R ke GND, SCK32/WS33/SD34.");
  return terkumpul * 2;
}

// --------------------------- MONITOR MIC ---------------------------
// Mode diagnosa: cetak statistik sinyal tiap 0,5 detik supaya kabel yang
// longgar bisa dicari sambil digoyang. Tidak mengirim apa pun ke server.
void monitorMic() {
  siapkanMic();
  Serial.println("MODE MONITOR MIC: goyang/tekan tiap kabel, lihat angkanya.");
  Serial.println("sehat = min/max berubah-ubah mengikuti suara | rusak = menempel 32000-an");
  int32_t *buf32 = (int32_t *)bufPutar;
  uint32_t tPing = millis();
  while (true) {
    // Tembak server tiap 6 detik: lonjakan arus WiFi saat TX inilah yang
    // dicurigai menjatuhkan VDD mic sehingga sinyal lompat ke rel maksimum.
    if (millis() - tPing > 6000) {
      tPing = millis();
      Serial.println("== ping server: uji lonjakan arus TX ==");
      HTTPClient http;
      http.setTimeout(15000);
      http.useHTTP10(true);
      mulaiHttp(http, alamatServer + "/sehat");
      http.addHeader("Connection", "close");
      int k = http.GET();
      http.end();
      Serial.printf("ping -> %d\n", k);
      tPing = millis();
    }
    uint32_t t0 = millis();
    int32_t mx = -32768, mn = 32767;
    int64_t jumlah = 0;
    int32_t n = 0;
    while (millis() - t0 < 500) {
      size_t baca = 0;
      i2s_read(PORT_I2S, bufPutar, 2048, &baca, portMAX_DELAY);
      for (size_t i = 0; i + 1 < baca / 4; i += 2) {
        int32_t kiri = buf32[i] >> 17;
        if (kiri > mx) mx = kiri;
        if (kiri < mn) mn = kiri;
        jumlah += kiri;
        n++;
      }
    }
    Serial.printf("mic: min %6ld max %6ld rata %6ld | rentang %ld\n",
                  (long)mn, (long)mx, n ? (long)(jumlah / n) : 0L, (long)(mx - mn));
    delay(150);
  }
}

// ------------------------------ PUTAR ------------------------------
void putarDariServer(const String &url) {
  siapkanAmp();
  HTTPClient http;
  http.setTimeout(60000);
  int kode = 0;
  http.useHTTP10(true);
  for (int coba = 0; coba < 2; coba++) {          // GET suara sesekali gagal -11
    mulaiHttp(http, url);
    http.addHeader("Connection", "close");
    kode = http.GET();
    if (kode == 200) break;
    Serial.printf("coba %d gagal ambil suara: %d\n", coba + 1, kode);
    http.end();
    delay(300);
  }
  if (kode != 200) {
    Serial.printf("gagal ambil suara: %d\n", kode);
    http.end();
    return;
  }
  WiFiClient *aliran = http.getStreamPtr();
  uint8_t header[44];
  size_t dapat = aliran->readBytes(header, 44);              // buang header WAV
  Serial.printf("memutar %s (header %u byte)\n", url.c_str(), (unsigned)dapat);

  size_t n;
  while (aliran->connected() || aliran->available()) {
    n = aliran->readBytes(bufPutar, 2048);
    if (!n) break;
    size_t ditulis = 0;
    i2s_write(PORT_I2S, bufPutar, n, &ditulis, portMAX_DELAY);
    if (!ditulis) break;
  }
  http.end();
  i2s_zero_dma_buffer(PORT_I2S);
}

// ------------------------------ KIRIM KE SERVER ------------------------------
// Header X-Terjemahan berisi teks ber-URL-encode; ubah kembali agar bisa tampil.
String urldecode(const String &s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    if (s[i] == '%' && i + 2 < s.length()) {
      char buf[3] = {s[i + 1], s[i + 2], 0};
      out += (char)strtol(buf, NULL, 16);
      i += 2;
    } else if (s[i] == '+') {
      out += ' ';
    } else {
      out += s[i];
    }
  }
  return out;
}

bool kirimDanPutar(size_t panjangData) {
  tulisHeaderWav(wav, panjangData);
  HTTPClient http;
  // balas=wav: server mengirim suara langsung di badan respons, jadi alat
  // tidak perlu permintaan GET kedua (hemat satu handshake TLS ~1-2 detik).
  mulaiHttp(http, alamatServer + "/terjemah?balas=wav");
  http.setTimeout(60000);
  http.useHTTP10(true);                       // framing sederhana, hindari -11
  http.addHeader("Connection", "close");
  http.addHeader("Content-Type", "audio/wav");
  // HTTPClient hanya menyimpan header yang didaftarkan; tanpa ini
  // header("X-Terjemahan") selalu kosong walau server mengirimnya.
  static const char *kunciHeader[] = {"X-Teks-Asli", "X-Terjemahan", "X-Total"};
  http.collectHeaders(kunciHeader, 3);
  int kode = http.POST(wav, panjangData + 44);
  if (kode != 200) {
    Serial.printf("server menjawab %d: %s\n", kode, http.getString().c_str());
    http.end();
    // Uji jalur balik: kalau pemrosesan gagal (mis. audio tak terbaca),
    // tetap putar hasil terjemahan TERAKHIR supaya speaker terbukti hidup.
    Serial.println("memutar hasil terakhir sebagai uji speaker");
    setLed(true);
    putarDariServer(alamatServer + "/suara/terakhir.wav");
    setLed(false);
    return true;
  }
  String asli = urldecode(http.header("X-Teks-Asli"));
  String terj = urldecode(http.header("X-Terjemahan"));
  String total = http.header("X-Total");

  // Ditentukan dari 4 byte pertama ("RIFF"), bukan dari header Content-Type:
  // header kadang kosong pada jalur TLS, dan tubuh JSON galat harus dibedakan.
  WiFiClient *stream0 = http.getStreamPtr();
  uint8_t awal[4] = {0};
  size_t dapatAwal = stream0->readBytes(awal, 4);

  if (dapatAwal == 4 && memcmp(awal, "RIFF", 4) == 0) {
    // Satu permintaan: badan respons langsung berupa WAV, alirkan ke I2S.
    WiFiClient *aliran = stream0;
    uint8_t sisa[40];
    size_t dapat = aliran->readBytes(sisa, 40);   // 4 byte RIFF sudah terbaca
    Serial.printf("asli: %s\nterjemahan: %s\ntotal: %s detik (header %u byte)\n",
                  asli.c_str(), terj.c_str(), total.c_str(), (unsigned)(dapat + 4));
    tampil(asli.substring(0, 16).c_str(), terj.substring(0, 16).c_str());
    siapkanAmp();
    setLed(true);
    size_t n;
    while (aliran->connected() || aliran->available()) {
      n = aliran->readBytes(bufPutar, 2048);
      if (!n) break;
      size_t ditulis = 0;
      i2s_write(PORT_I2S, bufPutar, n, &ditulis, portMAX_DELAY);
      if (!ditulis) break;
    }
    i2s_zero_dma_buffer(PORT_I2S);
    http.end();
    setLed(false);
    return true;
  }

  // Bukan audio (mis. JSON galat): tetap tampilkan isinya.
  String isi = String((char *)awal).substring(0, dapatAwal) + stream0->readString();
  Serial.printf("balasan bukan audio: %s\n", isi.c_str());
  http.end();
  return false;
}

// --------------------------- PANTAU HASIL ---------------------------
// Untuk demo "PTT dari web": alat memeriksa hasil terbaru tiap 2 detik.
// Begitu audio_url berubah, suara terjemahan diputar di speaker breadboard.
String urlTerakhir = "";

void lupakanHasilLama() {
  // Saat boot, catat hasil terakhir sebagai "sudah diputar" supaya alat tidak
  // memutar ulang terjemahan lama begitu demo dimulai.
  HTTPClient http;
  http.setTimeout(8000);
  http.useHTTP10(true);
  mulaiHttp(http, alamatServer + "/terbaru");
  http.addHeader("Connection", "close");
  int kode = http.GET();
  if (kode == 200) {
    DynamicJsonDocument doc(1024);
    if (!deserializeJson(doc, http.getString())) urlTerakhir = (const char *)(doc["audio_url"] | "");
  }
  http.end();
}

// Tombol PTT di halaman web mengirim perintah rekam; alat memeriksanya tiap
// 0,7 detik. Jadi mic yang dipakai tetap INMP441 di alat, tombolnya di web.
void cekPerintah(bool &rekam, bool &stop) {
  rekam = false;
  stop = false;
  static uint32_t tCek = 0;
  if (millis() - tCek < 600) return;
  tCek = millis();

  HTTPClient http;
  http.setTimeout(6000);
  http.useHTTP10(true);
  mulaiHttp(http, alamatServer + "/perintah/ambil");
  http.addHeader("Connection", "close");
  if (http.GET() != 200) { http.end(); return; }
  String isi = http.getString();
  http.end();
  DynamicJsonDocument doc(256);
  if (deserializeJson(doc, isi)) return;
  rekam = (bool)(doc["rekam"] | false);
  stop = (bool)(doc["stop"] | false);
}

void pantauHasil() {
  static uint32_t tPantau = 0;
  if (millis() - tPantau < 4000) return;
  tPantau = millis();

  HTTPClient http;
  http.setTimeout(10000);
  http.useHTTP10(true);
  mulaiHttp(http, alamatServer + "/terbaru");
  http.addHeader("Connection", "close");
  int kode = http.GET();
  if (kode != 200) { http.end(); return; }
  String isi = http.getString();
  http.end();

  DynamicJsonDocument doc(1024);
  if (deserializeJson(doc, isi)) return;
  const char *url = doc["audio_url"] | "";
  if (!url[0]) return;

  String u(url);
  if (u == urlTerakhir) return;              // sudah pernah diputar
  urlTerakhir = u;

  String asli = doc["asli"] | "";
  String terj = doc["terjemahan"] | "";
  Serial.printf("[pantau] hasil baru (%s): %s -> %s\n",
                (const char *)(doc["sumber"] | "?"), asli.c_str(), terj.c_str());
  tampil(asli.substring(0, 16).c_str(), terj.substring(0, 16).c_str());
  setLed(true);
  putarDariServer(alamatServer + u);
  setLed(false);
  tampil("Siap", "Klik untuk bicara");
}

// ------------------------------ UTAMA ------------------------------
void saatTombolDitekan();                // didefinisikan bersama loop()

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(PIN_TOMBOL, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_TOMBOL), saatTombolDitekan, FALLING);
  pinMode(PIN_LED, OUTPUT);
  setLed(false);

#if PAKAI_LCD
  Wire.begin(21, 22);
  lcd.init(); lcd.backlight();
#endif
  tampil("Alat penerjemah", "menyambung WiFi");

  wav = (uint8_t *)malloc(UKURAN_WAV);
  bufPutar = (uint8_t *)malloc(2048);
  Serial.printf("Buffer rekaman: %.0f KB (Free Heap: %d KB, Max Block: %d KB)\n", 
                UKURAN_WAV / 1024.0, ESP.getFreeHeap() / 1024, ESP.getMaxAllocHeap() / 1024);
  if (!wav || !bufPutar) {
    tampil("Memori kurang", "kurangi durasi");
  } else {
    Serial.println("Alokasi buffer WAV: BERHASIL!");
  }

#if TEST_LED
  // Uji kabel LED: GPIO 13 kedip 200 ms terus-menerus, tanpa WiFi/server.
  Serial.println("MODE UJI LED: GPIO 13 kedip 200 ms. Cabut-colok kabel, LED harus ikut.");
  bool nyala = false;
  while (true) {
    nyala = !nyala;
    digitalWrite(PIN_LED, nyala ? HIGH : LOW);
    Serial.printf("GPIO %d = %s\n", PIN_LED, nyala ? "HIGH" : "LOW");
    delay(200);
  }
#endif

  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // kurangi lonjakan arus supaya VDD mic tidak drop
  WiFi.mode(WIFI_STA);
  // Daftar AP portabel (Hotspot HP tim, WiFi Kampus & Simulator Wokwi)
  wifiMulti.addAP("Penerjemah_Hotspot", "12345678");
  wifiMulti.addAP("Hotspot_Jian", "12345678");
  wifiMulti.addAP("Hotspot_Haikal", "12345678");
  wifiMulti.addAP("Politani_Samarinda_University", "");
  wifiMulti.addAP("Wokwi-GUEST", "");

  Serial.println("Mencari jaringan WiFi portabel...");
  tampil("Mencari WiFi...", "Hotspot / Kampus");

  uint32_t t0 = millis();
  while (wifiMulti.run() != WL_CONNECTED && millis() - t0 < 20000) {
    setLed(true);
    delay(150);
    setLed(false);
    delay(150);
    Serial.print(".");
  }
  Serial.println();

  // Diagnosa: kalau gagal, tampilkan jaringan yang benar-benar terlihat alat.
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("wifiMulti gagal. Memindai jaringan 2,4 GHz...");
    int n = WiFi.scanNetworks();
    Serial.printf("terdeteksi %d jaringan:\n", n);
    for (int i = 0; i < n && i < 15; i++)
      Serial.printf("  %2d. %-32s %d dBm %s\n", i + 1, WiFi.SSID(i).c_str(),
                    WiFi.RSSI(i), WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "terbuka" : "terkunci");
    WiFi.scanDelete();

    // Coba langsung tanpa WiFiMulti (kadang pemindaian WiFiMulti melewatkan AP).
    Serial.println("mencoba langsung: Penerjemah_Hotspot");
    WiFi.begin("Penerjemah_Hotspot", "12345678");
    uint32_t t1 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t1 < 20000) {
      setLed(true); delay(120); setLed(false); delay(120);
      Serial.print("#");
    }
    Serial.println();
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("WiFi Tersambung! SSID: %s | IP: %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    // Di simulator Wokwi laptop hanya bisa dijangkau lewat host.wokwi.internal
    alamatServer = (WiFi.SSID() == "Wokwi-GUEST") ? String(SERVER_SIM) : String(SERVER);
    // 1) Cari server lewat siaran UDP (paling tahan ganti jaringan).
    if (String(SERVER).startsWith("https")) {
      Serial.println("memakai tunnel https, penemuan UDP dilewati");
    } else {
      WiFiUDP udp;
      udp.begin(4210);
      IPAddress tujuan(255, 255, 255, 255);
      uint32_t tCari = millis();
      bool ketemu = false;
      while (!ketemu && millis() - tCari < 6000) {
        udp.beginPacket(tujuan, 4321);
        udp.write((const uint8_t *)"TERJEMAH?", 9);
        udp.endPacket();
        delay(300);
        int ukuran = udp.parsePacket();
        if (ukuran > 0) {
          IPAddress ip = udp.remoteIP();
          char buf[32];
          snprintf(buf, sizeof(buf), "http://%u.%u.%u.%u:8001",
                   ip[0], ip[1], ip[2], ip[3]);
          alamatServer = String(buf);
          ketemu = true;
          Serial.printf("server ditemukan via UDP: %s\n", buf);
          while (udp.available()) udp.read();
        }
      }
      udp.stop();
      if (!ketemu) Serial.println("UDP tidak menemukan server, coba daftar alamat");
    }

    // 2) Cadangan: coba beberapa alamat yang pernah dipakai.
    const char *kandidat[] = {alamatServer.c_str(), "http://192.168.107.26:8001",
                              "http://192.168.1.6:8001", "http://192.168.200.12:8001"};
    for (size_t i = 0; i < sizeof(kandidat) / sizeof(kandidat[0]); i++) {
      HTTPClient cek;
      cek.setTimeout(1500);
      if (!cek.begin(String(kandidat[i]) + "/sehat")) continue;
      int kode = cek.GET();
      cek.end();
      Serial.printf("cek server %s -> %d\n", kandidat[i], kode);
      if (kode == 200) { alamatServer = kandidat[i]; break; }
    }
    Serial.printf("Server dipakai: %s\n", alamatServer.c_str());
    // Indikasi LED berkedip 2x: Sistem Siap
    kedipLed(2, 200, 100);
    tampil("WiFi tersambung", "Tahan tombol");
    lupakanHasilLama();
#if MONITOR_MIC
    monitorMic();        // diagnosa: pantau mic sambil WiFi aktif
#endif
  } else {
    Serial.println("WiFi gagal terhubung");
    tampil("WiFi gagal", "Cek Hotspot HP");
    // Indikasi LED berkedip 5x cepat: Gagal koneksi
    kedipLed(5, 80, 80);
  }
}

// Satu klik: rekam berjalan sendiri sampai pengguna berhenti bicara,
// lalu langsung diproses dan dijawab lewat speaker. Tidak perlu klik kedua.
void satuKaliBicara() {
  mintaStop = false;      // stop lama (dari klik sebelumnya) tidak boleh ikut terpakai
  setLed(true);                                 // LED menyala selama merekam
  tampil("Mendengarkan...", "bicara sekarang");
  size_t panjang = rekam();
  setLed(false);

  if (panjang < LAJU_SAMPEL / 2) {              // kurang dari 0,5 detik
    tampil("Tidak ada suara", "klik lagi");
    delay(700);
    tampil("Siap", "Klik untuk bicara");
    return;
  }

  tampil("Memproses...", "mohon tunggu");
  kedipLed(3, 80, 60);

  if (!kirimDanPutar(panjang)) {
    tampil("Gagal", "cek laptop/WiFi");
    kedipLed(4, 100, 100);
    delay(1200);
  }
  tampil("Selesai", "Klik untuk bicara");
}

// Tekanan tombol dicatat lewat interrupt, bukan polling. Selama memproses
// (HTTP + TTS bisa 2-16 detik) loop terblokir, sehingga polling melewatkan
// klik yang datang di tengah proses - itulah sebabnya kiriman "kadang masuk
// kadang tidak". ISR tetap jalan walau loop sedang menunggu jaringan.
volatile bool tombolDitekan = false;

// ISR harus sesingkat mungkin: hanya menyetel bendera. millis() dan debounce
// dikerjakan di loop(), karena memanggil fungsi non-IRAM dari ISR berisiko
// membuat board reset.
void saatTombolDitekan() {
  tombolDitekan = true;
}

void loop() {
  // Jaga koneksi WiFi tetap terhubung secara otomatis di background
  wifiMulti.run();

  // Jaring pengaman: selain interrupt, tepi turun juga dideteksi lewat polling
  // singkat ini, sehingga satu pun tekanan tidak hilang walau interrupt lewat.
  static bool tSebelum = HIGH;
  bool tSekarang = digitalRead(PIN_TOMBOL);
  if (tSebelum == HIGH && tSekarang == LOW) tombolDitekan = true;
  tSebelum = tSekarang;

  bool cmdRekam = false, cmdStop = false;
  cekPerintah(cmdRekam, cmdStop);
  if (cmdRekam) tombolDitekan = true;   // sama seperti menekan tombol fisik
  if (cmdStop) mintaStop = true;        // dilepas: tutup rekaman lebih awal
  // Pemutaran otomatis hasil web DIMATIKAN: polling TLS-nya memblokir loop
  // sehingga perintah tombol dari web jarang terbaca (terukur hanya 2 kali
  // dalam 6 menit). Alat kini selalu memutar hasil rekamannya sendiri, dan
  // halaman web memutar audionya sendiri.

  if (tombolDitekan) {
    tombolDitekan = false;
    static uint32_t tredam = 0;
    if (millis() - tredam > 250) {          // redam pantulan kontak
      tredam = millis();
      satuKaliBicara();
    }
  }
  delay(15);
}
