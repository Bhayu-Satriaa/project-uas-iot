import sys
import time

import serial

sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")

durasi = float(sys.argv[1]) if len(sys.argv) > 1 else 60
s = serial.Serial("COM7", 115200, timeout=1)
t0 = time.time()
while time.time() - t0 < durasi:
    baris = s.readline()
    if baris:
        print(baris.decode("utf-8", errors="replace").rstrip(), flush=True)
s.close()
