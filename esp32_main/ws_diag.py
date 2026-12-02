# -*- coding: utf-8 -*-
import serial, threading, time, socket, base64, os, struct, urllib.request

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
time.sleep(1)

# 等板子就绪并记录探测到的 IP
ip = None
for _ in range(30):
    for cand in ('192.168.3.170',):
        try:
            r = urllib.request.urlopen('http://%s/' % cand, timeout=2)
            if True:  # 200 也已跟随重定向
                ip = cand
                break
        except Exception:
            pass
    if ip:
        break
    time.sleep(0.5)
print('server ip =', ip)

def send_frame(s, payload):
    mask = os.urandom(4)
    n = len(payload)
    hdr = bytes([0x80 | 0x02])
    if n < 126: hdr += bytes([0x80 | n])
    else: hdr += bytes([0x80 | 126]) + struct.pack('>H', n)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    s.sendall(hdr + mask + masked)

if ip:
    s = socket.create_connection((ip, 8081), timeout=8)
    k = base64.b64encode(os.urandom(16)).decode()
    s.sendall(("GET / HTTP/1.1\r\nHost: %s:8081\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (ip, k)).encode())
    s.recv(200)
    hello = b'\x01\x02' + struct.pack('>H', 3) + struct.pack('>HHH', 2, 3, 4) + struct.pack('>H', 1) + struct.pack('>H', 47)
    hello += bytes([12]) + b'EaglercraftX' + bytes([5]) + b'1.8.8' + b'\x00\x00'
    send_frame(s, hello); time.sleep(0.2); s.recv(300)
    login = b'\x04' + bytes([8]) + b'TestUser' + bytes([9]) + b'localhost' + b'\x00\x00\x00'
    send_frame(s, login); time.sleep(0.2); s.recv(300)
    send_frame(s, b'\x08')
    s.settimeout(1)
    buf = b''
    frames = []
    total = 0
    t0 = time.time()
    while time.time() - t0 < 25:
        try:
            d = s.recv(65536)
            if not d:
                print('EOF at', round(time.time()-t0, 1), 's')
                break
            buf += d
            total += len(d)
            while len(buf) >= 2:
                ln = buf[1] & 0x7F
                off = 2
                if ln == 126 and len(buf) >= 4:
                    ln = struct.unpack('>H', buf[2:4])[0]; off = 4
                elif ln == 127 and len(buf) >= 10:
                    ln = struct.unpack('>Q', buf[2:10])[0]; off = 10
                if len(buf) < off + ln: break
                frames.append(buf[off:off+ln])
                buf = buf[off+ln:]
        except socket.timeout:
            pass
    print('total bytes:', total, 'frames:', len(frames))
    ids = {}
    for fr in frames:
        if fr:
            i = 0; val = 0; shift = 0
            while i < len(fr) and i < 5:
                b = fr[i]; val |= (b & 0x7F) << shift
                i += 1
                if not (b & 0x80): break
                shift += 7
            ids.setdefault(val, [0, 0])
            ids[val][0] += 1
            ids[val][1] += len(fr)
    print('packet stats:', {hex(k): v for k, v in sorted(ids.items())})
    s.close()
time.sleep(1)

with open(r'C:\esp32_test\diag_full.log', 'w', encoding='utf-8') as f:
    for l in LOG:
        f.write(l + '\n')
print('LOG total lines:', len(LOG))
for i, l in enumerate(LOG):
    if 'mc_ws' in l or 'mc_eagler' in l or 'mc_proto' in l or 'ip:' in l or 'begin spawn' in l or 'chunk' in l.lower() or 'spawn chunks' in l:
        print('>>>', i, l.strip())
