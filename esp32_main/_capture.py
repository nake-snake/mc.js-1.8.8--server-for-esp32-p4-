"""抓串口日志到文件。用法: python _capture.py <秒数> <输出文件>"""
import sys, time, serial

secs = int(sys.argv[1]) if len(sys.argv) > 1 else 30
out = sys.argv[2] if len(sys.argv) > 2 else '_capture.txt'
port = 'COM15'

ser = serial.Serial(port, 115200, timeout=0.2)
t0 = time.time()
lines = []
with open(out, 'w', encoding='utf-8', errors='replace') as f:
    while time.time() - t0 < secs:
        try:
            data = ser.read(4096)
            if data:
                txt = data.decode('utf-8', errors='replace')
                f.write(txt)
                f.flush()
        except Exception as e:
            f.write(f'[capture error: {e}]\n')
            f.flush()
            break
ser.close()
print(f'captured {secs}s -> {out}, {len(lines)} lines')
