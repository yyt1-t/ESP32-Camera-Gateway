"""通过 DTR/RTS 脉冲复位 ESP32，并抓取复位后 N 秒完整启动日志"""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM14"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0
out = sys.argv[3] if len(sys.argv) > 3 else "reset_boot.log"

ser = serial.Serial(port, 2000000, timeout=0.2)
# 标准硬复位脉冲（不进入下载模式）
ser.dtr = False
ser.rts = True
time.sleep(0.1)
ser.dtr = True
time.sleep(0.1)
ser.dtr = False
ser.rts = False

buf = bytearray()
t0 = time.time()
while time.time() - t0 < seconds:
    buf += ser.read(4096)
ser.close()
with open(out, "wb") as f:
    f.write(buf)
print(f"captured {len(buf)} bytes -> {out}")
