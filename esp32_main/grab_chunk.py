# -*- coding: utf-8 -*-
import socket, base64, os, struct, time, urllib.request, binascii

ip = None
for _ in range(30):
    try:
        r = urllib.request.urlopen('http://192.168.3.170/', timeout=3)
        ip = '192.168.3.170'
        break
    except Exception:
        time.sleep(0.5)
print('ip =', ip)
if not ip:
    raise SystemExit('no server')

def send_frame(s, payload):
    mask = os.urandom(4)
    n = len(payload)
    hdr = bytes([0x80 | 0x02])
    if n < 126: hdr += bytes([0x80 | n])
    else: hdr += bytes([0x80 | 126]) + struct.pack('>H', n)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    s.sendall(hdr + mask + masked)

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
s.settimeout(2)
buf = b''
chunks = []
t0 = time.time()
while time.time() - t0 < 8:
    try:
        d = s.recv(65536)
        if not d: break
        buf += d
        while len(buf) >= 2:
            ln = buf[1] & 0x7F
            off = 2
            if ln == 126 and len(buf) >= 4:
                ln = struct.unpack('>H', buf[2:4])[0]; off = 4
            elif ln == 127 and len(buf) >= 10:
                ln = struct.unpack('>Q', buf[2:10])[0]; off = 10
            if len(buf) < off + ln: break
            frame = buf[off:off+ln]
            buf = buf[off+ln:]
            if frame and frame[0] == 0x21:
                chunks.append(frame)
    except socket.timeout:
        pass
s.close()
print('chunk frames:', len(chunks))
if chunks:
    with open(r'C:\esp32_test\chunk_hex.bin', 'wb') as f:
        f.write(chunks[0])
    print('first chunk frame saved, len =', len(chunks[0]))
    print('head hex:', binascii.hexlify(chunks[0][:40]).decode())
