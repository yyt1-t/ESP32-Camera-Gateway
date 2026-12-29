# 从指定串口抓取 N 秒日志到文件并打印（日志为 UTF-8）
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM15"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0
out = sys.argv[3] if len(sys.argv) > 3 else "serial_capture.log"
baud = int(sys.argv[4]) if len(sys.argv) > 4 else 2000000

ser = serial.Serial(port, baud, timeout=0.2)
ser.reset_input_buffer()
buf = bytearray()
t0 = time.time()
while time.time() - t0 < seconds:
    buf += ser.read(4096)
ser.close()

text = buf.decode("utf-8", errors="replace")
with open(out, "w", encoding="utf-8") as f:
    f.write(text)
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
print(text)
print(f"--- captured {len(buf)} bytes in {seconds}s -> {out}", file=sys.stderr)
