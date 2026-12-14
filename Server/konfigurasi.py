"""Konfigurasi server penerjemah.

PENTING: berkas ini TIDAK menyimpan kunci API. Kunci dibaca dari:
  1) variabel lingkungan GATEWAY_KEY
  2) ~/.hermes/.env  (variabel HERMES_CUSTOM_172_26_96_1_20128_API_KEY)
"""
import os
import pathlib
import subprocess

NAMA_VAR_KUNCI = "HERMES_CUSTOM_172_26_96_1_20128_API_KEY"


def _dari_env_file(nama):
    for p in [pathlib.Path.home() / ".hermes/.env", pathlib.Path.home() / ".env"]:
        if p.exists():
            for baris in p.read_text().splitlines():
                if "=" in baris and not baris.strip().startswith("#"):
                    k, v = baris.split("=", 1)
                    if k.strip() == nama:
                        return v.strip().strip('"').strip("'")
    return None


def _port_terbuka(host, port=20128):
    import socket
    try:
        with socket.create_connection((host, port), timeout=0.5):
            return True
    except OSError:
        return False


def ip_host_windows():
    """Alamat 9Router (berjalan di Windows), dipakai server ini.

    - Windows native  -> 127.0.0.1
    - WSL             -> IP host Windows (= default gateway WSL)
    - Linux native    -> 127.0.0.1 (9Router jalan di mesin yang sama)
    """
    if os.name == "nt":
        return "127.0.0.1"
    try:
        wsl = "microsoft" in pathlib.Path("/proc/version").read_text().lower()
    except Exception:
        wsl = False
    if wsl:
        try:
            out = subprocess.run(
                ["bash", "-lc", "ip route | grep default | awk '{print $3}'"],
                capture_output=True, text=True, timeout=5).stdout.strip().splitlines()
            if out:
                return out[0]
        except Exception:
            pass
    return "127.0.0.1"


_GAWANG = ip_host_windows()
if _GAWANG != "127.0.0.1" and not _port_terbuka(_GAWANG):
    _GAWANG = "127.0.0.1"      # host Windows tidak menjawab: coba lokal

GATEWAY_URL = os.getenv("GATEWAY_URL") or f"http://{_GAWANG}:20128"
GATEWAY_KEY = (os.getenv("GATEWAY_KEY")
               or os.getenv(NAMA_VAR_KUNCI)
               or _dari_env_file(NAMA_VAR_KUNCI))

# Model & suara (bisa diubah lewat variabel lingkungan)
MODEL_TERJEMAH = os.getenv("MODEL_TERJEMAH", "spacehost/gpt-5.4-nano")   # 1,21 s rerata, mutu setara
# Cadangan bila model utama ditolak gateway (habis kredit / rate limit)
MODEL_CADANGAN = os.getenv("MODEL_CADANGAN", "Aivokey/deepseek-v4.1-flash")   # 1,93 s
SUARA = {
    "id": os.getenv("SUARA_ID", "id-ID-GadisNeural"),
    "en": os.getenv("SUARA_EN", "en-US-AriaNeural"),
}
BAHASA = {"id": "Indonesian", "en": "English"}
# TTS Gemini (kualitas jauh lebih natural, 2,9-3,5 s). Kuota gratis terbatas,
# jadi selalu ada cadangan Google Translate TTS di belakangnya.
TTS_GEMINI = os.getenv("TTS_GEMINI", "0") == "1"   # 0 = Google TTS (0,6-1,6 s), 1 = Gemini (3,5 s)
MODEL_TTS_GEMINI = os.getenv("MODEL_TTS_GEMINI", "gemini-2.5-flash-preview-tts")
SUARA_GEMINI = os.getenv("SUARA_GEMINI", "Kore")
MODEL_STT = os.getenv("MODEL_STT", "base")    # whisper lokal (cadangan)
# Gemini Transcribe (terukur 0,39-0,78 s, 8/8 benar). Kuota gratis terbatas,
# jadi whisper lokal tetap dipakai bila Gemini menolak.
STT_GEMINI = os.getenv("STT_GEMINI", "1") == "1"
MODEL_STT_GEMINI = os.getenv("MODEL_STT_GEMINI", "gemini-transcribe-1")

# Lokasi berkas
DIR_SERVER = pathlib.Path(__file__).resolve().parent
DIR_SAMPEL = DIR_SERVER / "sampel_audio"
DIR_SUARA = DIR_SERVER / "suara_hasil"
BERKAS_RIWAYAT = DIR_SERVER / "riwayat.jsonl"
