"""Server penerjemah - versi sederhana (satu tombol, tanpa musik).

Alur yang dipakai alat:
    1. tombol ditekan-tahan -> ESP32 merekam suara
    2. tombol dilepas       -> ESP32 kirim audio ke POST /terjemah
    3. server              -> pengenal suara -> terjemah -> suara
    4. ESP32 memutar MP3 dari alamat yang dikembalikan (audio_url)

Cara menjalankan:
    python3 server_terjemah.py            # port 8000

Endpoint:
    GET  /sehat                            status server + kesiapan pengenal suara
    POST /terjemah?arah=id-en              body: audio WAV mentah  (dari ESP32)
    POST /terjemah?teks=Selamat+pagi       uji tanpa mikropon (arah otomatis bila kosong)
    GET  /audio/<nama>.mp3                 berkas suara hasil (diputar ESP32)
    GET  /riwayat                          20 percakapan terakhir
"""
import json
import time

from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import (FileResponse, HTMLResponse, JSONResponse,
                               PlainTextResponse, Response)

import pipeline
from konfigurasi import (BERKAS_RIWAYAT, DIR_SERVER, DIR_SUARA, GATEWAY_URL,
                         MODEL_STT, MODEL_TERJEMAH)

app = FastAPI(title="Server Penerjemah - satu tombol", version="2.0")


def _penemu_udp():
    """Jawab siaran penemuan dari alat supaya IP laptop tidak perlu di-hardcode.

    Alat menyiarkan "TERJEMAH?" ke UDP 4321; balasan apa pun membuat alat tahu
    IP kita dari alamat pengirim paket. Ini menyelesaikan masalah IP laptop yang
    berubah setiap kali ganti jaringan tanpa perlu flash ulang.
    """
    import socket
    import threading

    def loop():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("0.0.0.0", 4321))
        except OSError:
            return
        while True:
            try:
                data, addr = s.recvfrom(64)
                if data.strip().upper().startswith(b"TERJEMAH"):
                    s.sendto(b"TERJEMAH_OK:%d" % 8001, addr)
            except Exception:
                continue

    threading.Thread(target=loop, daemon=True).start()


@app.on_event("startup")
def _mulai_penemu():
    if not getattr(app.state, "penemu_aktif", False):
        _penemu_udp()
        app.state.penemu_aktif = True


@app.on_event("startup")
def _siapkan_model():
    """Muat model STT di awal supaya permintaan pertama dari alat tidak lambat."""
    pipeline.siapkan_stt()


@app.get("/sehat")
def sehat():
    return {
        "status": "ok",
        "gateway": GATEWAY_URL,
        "model_terjemah": MODEL_TERJEMAH,
        "pengenal_suara_lokal": pipeline.stt_siap(),
        "model_pengenal_suara": MODEL_STT if pipeline.stt_siap() else None,
    }


def _balas_wav(hasil):
    """Balas badan HTTP langsung berupa WAV + teks di header.

    Alat jadi cukup sekali jalan (satu handshake TLS) untuk kirim audio dan
    menerima suara. Menghilangkan satu permintaan GET = hemat 1-2 detik.
    """
    from urllib.parse import quote

    nama = hasil["audio_url"].rsplit("/", 1)[-1]
    berkas = DIR_SUARA / nama
    if not berkas.exists():
        raise HTTPException(503, "berkas suara hasil tidak ditemukan")
    return Response(content=berkas.read_bytes(), media_type="audio/wav",
                    headers={"X-Arah": hasil["arah"],
                             "X-Teks-Asli": quote(hasil["asli"][:160]),
                             "X-Terjemahan": quote(hasil["terjemahan"][:160]),
                             "X-Total": str(hasil["total"])})


@app.post("/terjemah")
async def terjemah(request: Request, arah: str | None = None, teks: str | None = None,
                   balas: str | None = None):
    if arah not in (None, "id-en", "en-id"):
        raise HTTPException(400, "arah harus 'id-en', 'en-id', atau dikosongkan (otomatis)")

    if teks:
        try:
            return JSONResponse(pipeline.proses(arah=arah, teks=teks, sumber="web"))
        except Exception as e:
            pipeline.STATUS.update(sedang=False, tahap="gagal", hasil=str(e))
            raise HTTPException(503, f"gagal memproses: {e}")

    audio_masuk = await request.body()
    if not audio_masuk:
        raise HTTPException(400, "body audio kosong; kirim WAV atau pakai parameter teks")

    berkas = DIR_SERVER / "masuk.wav"
    berkas.write_bytes(audio_masuk)
    try:
        hasil = pipeline.proses(arah=arah, berkas_audio=str(berkas), sumber="alat")
    except Exception as e:
        pipeline.STATUS.update(sedang=False, tahap="gagal", hasil=str(e))
        # Kegagalan juga dicatat supaya dashboard bisa menampilkan "ditolak",
        # bukan seolah kiriman tidak pernah masuk.
        try:
            with open(BERKAS_RIWAYAT, "a", encoding="utf-8") as f:
                f.write(json.dumps({"arah": arah or "-", "asli": "", "terjemahan": "",
                                    "sumber": "alat", "status": "gagal",
                                    "galat": str(e)[:160], "total": 0}, ensure_ascii=False) + "\n")
        except OSError:
            pass
        raise HTTPException(503, str(e))
    if balas == "wav":
        return _balas_wav(hasil)
    return JSONResponse(hasil)


# Tombol PTT di web mengirim perintah ke ALAT (mic INMP441), bukan merekam
# di browser. Alat mengambil perintah lewat polling /perintah/ambil.
_PERINTAH = {"rekam": False, "stop": False, "waktu": 0.0}


@app.post("/perintah")
def perintah(aksi: str = "rekam"):
    """aksi=rekam (tombol ditekan) atau aksi=stop (tombol dilepas)."""
    if aksi == "rekam":
        _PERINTAH.update(rekam=True, stop=False, waktu=time.time())
    elif aksi == "stop":
        _PERINTAH["stop"] = True
    return {"ok": True, "aksi": aksi}


@app.get("/perintah/ambil")
def ambil_perintah():
    """Alat memanggil ini; tiap perintah dihapus setelah diambil."""
    jawab = {"rekam": _PERINTAH["rekam"], "stop": _PERINTAH["stop"]}
    if _PERINTAH["rekam"]:
        _PERINTAH["rekam"] = False
    if _PERINTAH["stop"]:
        _PERINTAH["stop"] = False
    return jawab


@app.get("/terbaru")
def terbaru():
    """Hasil terakhir untuk dipantau alat (dipakai saat PTT dari web).

    Alat memanggil ini berkala; begitu audio_url berubah, alat memutar suara
    terjemahan di speaker breadboard, jadi satu kiriman dari web terdengar di
    dua tempat: speaker browser (Bluetooth) dan speaker alat.
    """
    if not BERKAS_RIWAYAT.exists():
        return {}
    baris = [b for b in BERKAS_RIWAYAT.read_text(encoding="utf-8").split("\n") if b.strip()]
    for b in reversed(baris):
        try:
            d = json.loads(b)
        except ValueError:
            continue
        if d.get("audio_url"):
            return {k: d.get(k) for k in ("audio_url", "asli", "terjemahan", "sumber", "total")}
    return {}


@app.get("/status")
def status():
    """Keadaan pemrosesan terkini, dipakai halaman /alat untuk umpan balik."""
    import time as _t
    d = dict(pipeline.STATUS)
    d["umur"] = round(_t.time() - d["mulai"], 2) if d["sedang"] else 0
    d["sejak"] = round(_t.time() - d["selesai"], 2) if d["selesai"] else None
    return d


@app.get("/suara/{nama}")
def suara(nama: str):
    berkas = DIR_SUARA / nama
    if not berkas.exists() or berkas.suffix not in (".mp3", ".wav"):
        raise HTTPException(404, "berkas suara tidak ditemukan")
    jenis = "audio/wav" if berkas.suffix == ".wav" else "audio/mpeg"
    return FileResponse(berkas, media_type=jenis)


@app.get("/statis/{nama}")
def statis(nama: str):
    """Berkas tampilan bersama (CSS/JS) supaya /monitor dan /alat satu bahasa visual."""
    berkas = DIR_SERVER / "statis" / nama
    if not berkas.exists() or berkas.suffix not in (".css", ".js", ".svg", ".png", ".woff2"):
        raise HTTPException(404, "berkas statis tidak ditemukan")
    return FileResponse(berkas)


@app.get("/riwayat")
def riwayat(batas: int = 20):
    if not BERKAS_RIWAYAT.exists():
        return {"jumlah": 0, "data": []}
    # split("\n"), bukan splitlines(): splitlines() juga memecah pada U+2028/U+2029
    # yang sah berada di dalam string JSON, sehingga satu baris valid terlihat rusak
    # dan endpoint ini balas 500 (dashboard lalu tampak "server tidak menjawab").
    baris = [b for b in BERKAS_RIWAYAT.read_text(encoding="utf-8").split("\n") if b.strip()]
    data = []
    for b in baris[-batas:]:
        try:
            data.append(json.loads(b))
        except json.JSONDecodeError:
            continue
    return {"jumlah": len(data), "data": data}


@app.get("/monitor", response_class=HTMLResponse)
def halaman_monitor():
    berkas = DIR_SERVER / "templates" / "monitor.html"
    if not berkas.exists():
        raise HTTPException(404, "Berkas template monitor.html tidak ditemukan")
    return HTMLResponse(content=berkas.read_text(encoding="utf-8"))


@app.get("/alat", response_class=HTMLResponse)
def halaman_alat_virtual():
    """Alat virtual: rekam dari mikrofon laptop lalu kirim ke /terjemah (tanpa ESP32)."""
    berkas = DIR_SERVER / "templates" / "alat_virtual.html"
    if not berkas.exists():
        raise HTTPException(404, "Berkas template alat_virtual.html tidak ditemukan")
    return HTMLResponse(content=berkas.read_text(encoding="utf-8"))


@app.get("/", response_class=PlainTextResponse)
def akar():
    return ("Server penerjemah (satu tombol) aktif.\n"
            "Alat virtual: GET /alat\n"
            "Dashboard : GET /monitor\n"
            "Status    : GET /sehat\n"
            "Uji cepat : POST /terjemah?teks=Selamat%20pagi%2C%20berapa%20harga%20ini\n"
            "Dari alat : POST /terjemah  (body audio WAV)\n")


if __name__ == "__main__":
    import os
    import uvicorn
    # PORT bisa diubah lewat lingkungan: port 8000 sering dipakai `php artisan serve`
    uvicorn.run(app, host="0.0.0.0", port=int(os.getenv("PORT", "8000")))
