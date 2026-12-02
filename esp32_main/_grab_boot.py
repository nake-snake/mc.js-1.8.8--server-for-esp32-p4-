# -*- coding: utf-8 -*-
"""复位 ESP32-P4 并抓取 25 秒启动日志（COM15 115200）"""
import serial, time, sys

PORT = 'COM15'
BAUD = 115200

s = serial.Serial(PORT, BAUD, timeout=0.5)
time.sleep(0.2)

# 通过 DTR/RTS 复位（ESP32 USB-UART 桥时序）
try:
    s.setDTR(False)
    s.setRTS(True)
    time.sleep(0.1)
    s.setDTR(True)
    s.setRTS(False)
    time.sleep(0.1)
except Exception as e:
    print('reset hint:', e)

t0 = time.time()
buf = b''
while time.time() - t0 < 25:
    data = s.read(4096)
    if data:
        buf += data
        try:
            sys.stdout.buffer.write(data)
            sys.stdout.flush()
        except Exception:
            pass

s.close()
print('\n=== CAPTURE DONE, total %d bytes ===' % len(buf))
