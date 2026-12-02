import socket,base64,os,time
s=socket.create_connection(("192.168.3.170",8081),timeout=8)
k=base64.b64encode(os.urandom(16)).decode()
s.sendall(("GET / HTTP/1.1\r\nHost: 192.168.3.170:8081\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n"%k).encode())
print(repr(s.recv(4096)[:80]))
time.sleep(5)
s.close()

