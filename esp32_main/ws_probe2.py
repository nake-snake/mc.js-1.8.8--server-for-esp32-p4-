import socket, base64, os, time, struct
s = socket.create_connection(("192.168.3.170", 8081), timeout=8)
k = base64.b64encode(os.urandom(16)).decode()
s.sendall(("GET / HTTP/1.1\r\nHost: 192.168.3.170:8081\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % k).encode())
r = s.recv(4096)
print("handshake:", r[:60])
# 发送一个二进制帧（未掩码客户端帧其实必须掩码；用服务端掩码位=0 测试帧被读）
# 正确客户端帧：FIN=1 opcode=2, MASK=1, len 2
payload = b"\x02\x00"
hlen = 0x80 | 0x02  # FIN + BINARY
mask = os.urandom(4)
masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
s.sendall(bytes([hlen, 0x80 | len(payload)]) + mask + masked)
time.sleep(4)
s.close()
print("done")
