# -*- coding: utf-8 -*-
import serial, threading, time, urllib.request, concurrent.futures

LOG = []
def reader(ser):
    buf = b''
    while True:
        try:
            data = ser.read(512)
            if data:
                buf += data
                while b'\n' in buf:
                    line, buf = buf.split(b'\n', 1)
                    LOG.append(line.decode('utf-8', 'replace'))
        except Exception:
            pass
        time.sleep(0.02)

ser = serial.Serial('COM15', 115200, timeout=0.2)
t = threading.Thread(target=reader, args=(ser,), daemon=True)
t.start()

# 等 35 秒让板子完全启动
time.sleep(35)

# 打印关键行
print('=== startup log (key lines) ===')
for l in LOG:
    if any(k in l for k in ('mc_wifi', 'ip:', 'WiFi 已连接', '启动完成', 'mc_server: ===', '开始发送', 'spawn chunks', 'httpd_sock_err', 'begin spawn', 'chunk', 'Reboot', 'panic', 'Guru')):
        print(l.rstrip())
print('LOG lines:', len(LOG))

# 扫描 IP
def probe(ip):
    try:
        r = urllib.request.urlopen('http://%s/' % ip, timeout=1.5)
        loc = r.headers.get('Location', '')
        if r.status in (301, 302) and 'server=ws' in loc:
            return ip, loc
    except Exception:
        pass
    return None

found = []
with concurrent.futures.ThreadPoolExecutor(50) as ex:
    futs = {ex.submit(probe, '192.168.3.%d' % i): i for i in range(1, 255)}
    for f in concurrent.futures.as_completed(futs):
        r = f.result()
        if r:
            found.append(r)
print('=== scan ===')
for ip, loc in found:
    print(ip, '->', loc)
print('found', len(found))
