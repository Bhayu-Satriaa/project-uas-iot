"""Inti pipeline penerjemah: pengenal suara -> terjemah -> suara.

Versi sederhana (tanpa musik, satu tombol):
- arah terjemahan bisa ditentukan otomatis dari bahasa yang terdeteksi
- hasil suara disimpan sebagai berkas MP3 dan dilayani lewat URL,
  supaya ESP32 cukup memutar dari alamat itu (tidak perlu menahan audio di memori).
"""
import base64
import json
import os
import pathlib
import threading
import time
import uuid

import requests

from konfigurasi import (BAHASA, BERKAS_RIWAYAT, DIR_SUARA, GATEWAY_KEY,
                         GATEWAY_URL, MODEL_CADANGAN, MODEL_STT, MODEL_TERJEMAH, SUARA)

HEAD = {"Authorization": f"Bearer {GATEWAY_KEY}", "Content-Type": "application/json"}


# --------------------------------------------------------------------------
def _ukur(fungsi, *args, **kwargs):
    t0 = time.time()
    hasil = fungsi(*args, **kwargs)
    return hasil, round(time.time() - t0, 2)


def deteksi_bahasa(teks):
    """Tebak bahasa teks: 'id' atau 'en'. Dipakai untuk menentukan arah otomatis."""
    t = (teks or "").lower()
    penanda_id = ["selamat", "berapa", "harga", "saya", "mau", "bisa", "tidak", "terima",
                  "kasih", "di mana", "ini", "itu", "apa", "pak", "bu", "kilo", "rupiah",
                  "berapa", "boleh", "jual", "beli", "tolong"]
    penanda_en = ["the", "is", "how", "much", "this", "can", "you", "i", "want", "to",
                  "buy", "where", "thank", "please", "do", "have", "price", "good",
                  "morning", "cheap", "help", "need"]
    skor_id = sum(1 for k in penanda_id if k in t)
    skor_en = sum(1 for k in penanda_en if k in t)
    return "en" if skor_en > skor_id else "id"


def tentukan_arah(teks=None, arah=None, bahasa_terdeteksi=None):
    """Tentukan arah terjemahan. Bila tidak dipaksa, arah diambil dari bahasa sumber."""
    if arah in ("id-en", "en-id"):
        return arah
    asal = bahasa_terdeteksi or deteksi_bahasa(teks)
    return "id-en" if asal == "id" else "en-id"


def terjemah(teks, arah="id-en"):
    """Terjemahkan teks memakai model di 9Router."""
    asal, tujuan = arah.split("-")
    pesan = [
        {"role": "system",
         "content": (f"You are a translator. Translate from {BAHASA[asal]} to "
                     f"{BAHASA[tujuan]}. Reply with the translation only - "
                     f"no explanation, no notes, no quotation marks.")},
        {"role": "user", "content": teks},
    ]
    r = requests.post(f"{GATEWAY_URL}/v1/chat/completions", headers=HEAD,
                      json={"model": MODEL_TERJEMAH, "messages": pesan,
                            "max_tokens": 400, "temperature": 0},
                      timeout=60)
    if r.status_code >= 400:
        # Fallback bila model utama habis kredit / rate limit
        r = requests.post(f"{GATEWAY_URL}/v1/chat/completions", headers=HEAD,
                          json={"model": MODEL_CADANGAN, "messages": pesan,
                                "max_tokens": 400, "temperature": 0},
                          timeout=60)
    r.raise_for_status()
    try:
        isi = r.json()["choices"][0]["message"]
    except Exception:
        import json
        clean_text = r.text.split("data: [DONE]")[0].strip()
        isi = json.loads(clean_text)["choices"][0]["message"]
    hasil = (isi.get("content") or "").strip()
    if not hasil:                     # sebagian model menaruh jawaban di field penalaran
        hasil = (isi.get("reasoning_content") or "").strip()
    if not hasil:
        raise RuntimeError("model tidak mengembalikan teks terjemahan")
    return hasil


_UA = {"User-Agent": "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 Chrome/126 Safari/537.36"}


def _suara_google(teks, bahasa="en"):
    """Cadangan TTS: endpoint Google Translate TTS (tanpa kunci, terukur 200).

    Dipakai karena Edge-TTS Microsoft diblokir penuh sejak Des 2026
    (gateway: "Bing TTS failed: 401 - ShowCaptcha"; edge-tts lokal: 403).
    Batas ~200 karakter per permintaan, jadi teks dipotong per kalimat.
    """
    kode = "id" if bahasa == "id" else "en"
    potong, kini = [], ""
    for kata in teks.split():
        if len(kini) + len(kata) + 1 > 180:
            potong.append(kini)
            kini = kata
        else:
            kini = f"{kini} {kata}".strip()
    if kini:
        potong.append(kini)

    hasil = b""
    for bagian in potong or [teks]:
        r = requests.get("https://translate.google.com/translate_tts",
                         params={"ie": "UTF-8", "q": bagian, "tl": kode, "client": "tw-ob"},
                         headers=_UA, timeout=30)
        if r.status_code != 200 or not r.content:
            raise RuntimeError(f"TTS cadangan gagal (HTTP {r.status_code})")
        hasil += r.content
    return hasil


def buat_suara(teks, bahasa="en", percobaan=2):
    """Hasilkan suara dari teks. Kembalian: byte MP3.

    Urutan: Edge-TTS lewat gateway -> Google Translate TTS. Edge-TTS sempat
    diblokir total, jadi jalur kedua ini yang membuat TTS tetap hidup.
    """
    data = {"model": f"edge-tts/{SUARA[bahasa]}", "input": teks, "response_format": "mp3"}
    for i in range(percobaan):
        try:
            r = requests.post(f"{GATEWAY_URL}/v1/audio/speech", headers=HEAD, json=data, timeout=60)
            if r.status_code == 200 and r.content:
                return r.content
        except requests.RequestException:
            pass
        if i < percobaan - 1:
            time.sleep(0.3)
    return _suara_google(teks, bahasa)


_model_stt = None
# Hanya satu rekaman diproses sekaligus. Tanpa ini, 3-4 kiriman alat yang
# bersamaan membuat whisper memakai 400-500% CPU dan seluruh server (termasuk
# halaman /monitor dan /alat) berhenti menjawab.
_kunci_stt = threading.Lock()


def _muat_stt():
    """Muat model sekali saja; memuat ulang tiap permintaan makan ~5 detik."""
    global _model_stt
    if _model_stt is None:
        from faster_whisper import WhisperModel
        # cpu_threads=6 terukur paling cepat di Ryzen 5 5500U (4,5 s vs 5,5 s di 4 thread)
        _model_stt = WhisperModel(MODEL_STT, device="cpu", compute_type="int8", cpu_threads=6)
    return _model_stt


def siapkan_stt():
    """Panggil saat server start supaya permintaan pertama tidak lebih lambat."""
    if not stt_siap():
        return False
    try:
        _muat_stt()
        return True
    except Exception:
        return False


def puncak_audio(berkas_audio):
    """Puncak amplitudo PCM 16 bit. 0 = rekaman benar-benar kosong (mic tak kirim data)."""
    import wave
    try:
        with wave.open(str(berkas_audio), "rb") as w:
            if w.getsampwidth() != 2:
                return None
            data = w.readframes(w.getnframes())
    except Exception:
        return None
    if not data:
        return 0
    import array
    sampel = array.array("h")
    sampel.frombytes(data[: len(data) // 2 * 2])
    return max(max(sampel), -min(sampel)) if sampel else 0


def _normalisasi(berkas_audio, target=0.85):
    """Naikkan volume rekaman alat supaya Whisper tidak mendengar 'suara jauh'.

    Rekaman ESP32 terukur RMS 0,008 (-42 dBFS) sementara rentang penuh 1,0 -
    level seperti ini membuat pengenal bahasa gagal (hasilnya aksara acak).
    Kembalian: path berkas sementara, atau berkas asli bila bukan WAV 16 bit.
    """
    import tempfile
    import wave

    import numpy as np
    try:
        with wave.open(str(berkas_audio), "rb") as w:
            if w.getsampwidth() != 2:
                return str(berkas_audio)
            fs, kanal = w.getframerate(), w.getnchannels()
            data = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)
    except Exception:
        return str(berkas_audio)
    if not data.size:
        return str(berkas_audio)
    puncak = float(np.abs(data).max()) / 32768.0
    if puncak < 1e-4 or puncak >= target:
        return str(berkas_audio)
    skala = min(8.0, target / puncak)          # batasi supaya derau tidak ikut meledak
    hasil = np.clip(data.astype(np.float32) * skala, -32768, 32767).astype(np.int16)
    tmp = tempfile.NamedTemporaryFile(suffix=".wav", delete=False)
    with wave.open(tmp.name, "wb") as w:
        w.setnchannels(kanal)
        w.setsampwidth(2)
        w.setframerate(fs)
        w.writeframes(hasil.tobytes())
    return tmp.name


def stt_lokal(berkas_audio, bahasa=None):
    """Pengenal suara lokal (faster-whisper).

    Tidak pernah mengarang teks: bila paket/model belum siap, lempar RuntimeError
    supaya server menjawab 503 dan hasil palsu tidak masuk laporan.
    """
    try:
        model = _muat_stt()
    except ImportError:
        raise RuntimeError("pengenal suara belum terpasang (faster-whisper tidak ada)")
    if not _kunci_stt.acquire(timeout=45):
        raise RuntimeError("server masih memproses rekaman lain, coba lagi sebentar")
    siap = _normalisasi(berkas_audio)
    try:
        # Batas waktu keras: audio yang tidak wajar bisa membuat whisper
        # mengulang puluhan detik. Lebih baik gagal cepat daripada alat menunggu.
        import concurrent.futures as _cf

        def _jalankan():
            seg, info_ = model.transcribe(siap, language=bahasa, beam_size=1,
                                          without_timestamps=True, condition_on_previous_text=False)
            return " ".join(s.text.strip() for s in seg).strip(), info_

        with _cf.ThreadPoolExecutor(max_workers=1) as ex:
            teks, info = ex.submit(_jalankan).result(timeout=25)
    finally:
        try:
            _kunci_stt.release()
        except RuntimeError:
            pass
        if siap != str(berkas_audio):
            try:
                import os
                os.unlink(siap)
            except OSError:
                pass
    if not teks:
        raise RuntimeError("tidak ada suara terbaca pada rekaman")
    return teks, getattr(info, "language", "id")


def stt_siap():
    try:
        import faster_whisper
        from faster_whisper import WhisperModel
        return True
    except Exception:
        return False


def ke_wav(mp3_bytes, laju=16000):
    """Ubah MP3 menjadi WAV PCM 16 bit mono 16 kHz.

    Tujuannya: ESP32 tidak perlu decoder MP3, cukup tulis sampel ke I2S.
    Memakai paket `av` (ikut terpasang bersama faster-whisper).
    Kembalian None bila paket belum ada.
    """
    try:
        import io
        import av
    except ImportError:
        return None
    buf = io.BytesIO()
    masuk = av.open(io.BytesIO(mp3_bytes), format="mp3")
    keluar = av.open(buf, mode="w", format="wav")
    aliran = keluar.add_stream("pcm_s16le", rate=laju, layout="mono")
    resampler = av.audio.resampler.AudioResampler(format="s16", layout="mono", rate=laju)
    for bingkai in masuk.decode(masuk.streams.audio[0]):
        for b2 in resampler.resample(bingkai):
            for paket in aliran.encode(b2):
                keluar.mux(paket)
    for paket in aliran.encode(None):
        keluar.mux(paket)
    keluar.close()
    return buf.getvalue()


# --------------------------------------------------------------------------
def proses(arah=None, teks=None, berkas_audio=None, simpan_riwayat=True):
    """Jalankan seluruh alur.

    `teks` diisi  -> tahap pengenal suara dilewati (untuk uji dari terminal).
    `arah` None   -> arah ditentukan otomatis dari bahasa yang terdeteksi.
    """
    hasil, waktu = {}, {}
    bahasa_sumber = None

    if teks is None:
        if not berkas_audio:
            raise ValueError("isi salah satu: teks atau berkas_audio")
        puncak = puncak_audio(berkas_audio)
        if puncak == 0:
            raise RuntimeError(
                "rekaman kosong (semua sampel 0): mikrofon tidak mengirim data. "
                "Cek VDD mic di 3V3, L/R ke GND, SCK=32 WS=33 SD=34, dan kabel data tidak tertukar"
            )
        teks, waktu["stt"] = _ukur(stt_lokal, berkas_audio)
        if isinstance(teks, tuple):
            teks, bahasa_sumber = teks

    arah = tentukan_arah(teks=teks, arah=arah, bahasa_terdeteksi=bahasa_sumber)
    asal, tujuan = arah.split("-")

    hasil.update({"arah": arah, "asli": teks})
    terjemahan, waktu["terjemah"] = _ukur(terjemah, teks, arah)
    hasil["terjemahan"] = terjemahan
    audio, waktu["suara"] = _ukur(buat_suara, terjemahan, tujuan)

    DIR_SUARA.mkdir(parents=True, exist_ok=True)
    nama = f"{uuid.uuid4().hex[:8]}.mp3"
    (DIR_SUARA / nama).write_bytes(audio)

    # Versi WAV untuk ESP32 (agar alat tidak perlu decoder MP3)
    wav = ke_wav(audio)
    nama_wav = None
    if wav:
        nama_wav = nama.replace(".mp3", ".wav")
        (DIR_SUARA / nama_wav).write_bytes(wav)

    # Nama tetap supaya alat bisa memutar hasil terakhir tanpa perlu membaca
    # JSON balasan (jalur TLS ke tunnel rawan timeout saat membaca body).
    try:
        import shutil
        if nama_wav:
            shutil.copyfile(DIR_SUARA / nama_wav, DIR_SUARA / "terakhir.wav")
        shutil.copyfile(DIR_SUARA / nama, DIR_SUARA / "terakhir.mp3")
    except OSError:
        pass

    hasil.update({
        # alat memakai audio_url; bila WAV tersedia, pakai itu
        "audio_url": f"/suara/{nama_wav or nama}",
        "audio_url_mp3": f"/suara/{nama}",
        "format_untuk_alat": "wav" if nama_wav else "mp3",
        "ukuran_audio": len(audio),
        "waktu": waktu,
        "total": round(sum(waktu.values()), 2),
    })
    # audio_b64 sangat besar (~15 KB) dan membuat ESP32 kehabisan buffer JSON,
    # jadi hanya dikirim bila diminta lewat SERTAKAN_B64=1.
    if os.getenv("SERTAKAN_B64") == "1":
        hasil["audio_b64"] = base64.b64encode(audio).decode()

    if simpan_riwayat:
        with open(BERKAS_RIWAYAT, "a", encoding="utf-8") as f:
            f.write(json.dumps({k: v for k, v in hasil.items() if k != "audio_b64"},
                               ensure_ascii=False) + "\n")
    return hasil
