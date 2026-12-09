"""Uji cepat server dari terminal (assert-based, tanpa framework).

Jalankan saat server sudah hidup:  python3 uji_server.py
"""
import os
import sys

import requests

DASAR = os.getenv("DASAR", "http://127.0.0.1:8001")


def cek(nama, benar, info=""):
    print(("OK   " if benar else "GAGAL") + f"  {nama}" + (f"  {info}" if info else ""))
    if not benar:
        sys.exit(1)


sehat = requests.get(f"{DASAR}/sehat", timeout=10).json()
cek("endpoint /sehat", sehat.get("status") == "ok", str(sehat.get("gateway")))

halaman = requests.get(f"{DASAR}/alat", timeout=10)
cek("halaman /alat", halaman.status_code == 200 and "Alat Virtual" in halaman.text,
    f"{len(halaman.text)} byte")

wav = requests.post(f"{DASAR}/terjemah", data=b"RIFF" + bytes(4000), timeout=60)
cek("audio tanpa STT -> 503 jujur", wav.status_code == 503, wav.json().get("detail", "")[:60])

teks = requests.post(f"{DASAR}/terjemah", params={"teks": "Berapa harga ini?"}, timeout=120).json()
cek("teks: ada asli + terjemahan", bool(teks.get("asli")) and bool(teks.get("terjemahan")),
    f"{teks.get('arah')} {teks.get('total')}s")
cek("teks: arah otomatis id-en", teks.get("arah") == "id-en")

suara = requests.get(DASAR + teks["audio_url_mp3"], timeout=30)
cek("berkas suara bisa diunduh", suara.status_code == 200 and len(suara.content) > 2000,
    f"{len(suara.content)} byte")

print("\nSemua uji lulus.")
