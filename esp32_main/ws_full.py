import serial, threading, time, socket, base64, os, struct, urllib.request

LOG = []
def reader(ser):
    buf = b''
    while True:
        try:
            data = ser.read(256)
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

# 等板子就绪
ready = False
for _ in range(40):
    try:
        r = urllib.request.urlopen('http://192.168.3.170/', timeout=2)
        if r.status == 302:
            ready = True
            break
    except Exception:
        pass
    time.sleep(0.5)
print('ready=', ready)

def send_frame(s, payload):
    mask = os.urandom(4)
    n = len(payload)
    hdr = bytes([0x80 | 0x02])
    if n < 126: hdr += bytes([0x80 | n])
    else: hdr += bytes([0x80 | 126]) + struct.pack('>H', n)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    s.sendall(hdr + mask + masked)

s = socket.create_connection(("192.168.3.170", 8081), timeout=8)
k = base64.b64encode(os.urandom(16)).decode()
s.sendall(("GET / HTTP/1.1\r\nHost: 192.168.3.170:8081\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % k).encode())
s.recv(200)

hello = b'\x01\x02' + struct.pack('>H', 3) + struct.pack('>HHH', 2, 3, 4) + struct.pack('>H', 1) + struct.pack('>H', 47)
hello += bytes([12]) + b'EaglercraftX' + bytes([5]) + b'1.8.8' + b'\x00\x00'
send_frame(s, hello); time.sleep(0.3); print("S1:", s.recv(300).hex())

login = b'\x04' + bytes([8]) + b'TestUser' + bytes([9]) + b'localhost' + b'\x00\x00\x00'
send_frame(s, login); time.sleep(0.3); print("S2:", s.recv(300).hex())

send_frame(s, b'\x08'); time.sleep(1.0)
s.settimeout(3)
try:
    d = s.recv(4096)
    print("S3 raw:", d.hex())
except Exception as e:
    print("S3 err:", e)
s.close()
time.sleep(0.5)

print('---- server log ----')
for l in LOG:
    print(l)
