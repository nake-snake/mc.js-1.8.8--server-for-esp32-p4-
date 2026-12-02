"""
mc_proxy.py - 把 ESP32 的网页(80)和游戏 WebSocket(8081)合并到一个端口

Cloudflare 快速隧道只能转发一个本地端口，而 ESP32 用了两个端口。
本代理监听本地 8080：
  - 收到 WebSocket 升级请求(Upgrade: websocket) → 转发到 ESP32:8081
  - 其它 HTTP 请求（网页/JS/资源）           → 转发到 ESP32:80
这样隧道只需指向 http://127.0.0.1:8080，朋友打开一个 https 地址即可网页+游戏全通。

纯标准库实现，无需安装任何依赖。
"""
import socket
import threading
import sys

LISTEN_HOST = "127.0.0.1"
LISTEN_PORT = 8080
ESP_HOST = "192.168.3.170"
HTTP_PORT = 80
WS_PORT = 8081

BUF = 64 * 1024


def pump(src, dst):
    """单向转发字节流，直到任一端关闭。"""
    try:
        while True:
            data = src.recv(BUF)
            if not data:
                break
            dst.sendall(data)
    except (OSError, ConnectionError):
        pass
    finally:
        try:
            dst.shutdown(socket.SHUT_WR)
        except OSError:
            pass


def handle(client):
    client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    # 关键：必须读到完整请求头(\r\n\r\n)再判断是不是 WebSocket 升级。
    # Cloudflare 转发的 WS 升级请求头更长(带 CF-* 头)，Upgrade 字段可能
    # 落在第二个 TCP 段；只读一次会漏判，误转到 80 端口 → 客户端等 101 超时。
    try:
        head = b""
        while b"\r\n\r\n" not in head:
            chunk = client.recv(BUF)
            if not chunk:
                client.close()
                return
            head += chunk
            if len(head) > 64 * 1024:
                client.close()
                return
    except OSError:
        client.close()
        return

    upper = head[:8192].upper()
    is_ws = (b"UPGRADE: WEBSOCKET" in upper) or (b"UPGRADE:WEBSOCKET" in upper)
    target_port = WS_PORT if is_ws else HTTP_PORT

    try:
        upstream = socket.create_connection((ESP_HOST, target_port), timeout=10)
    except OSError as e:
        print(f"[proxy] 连接 ESP32:{target_port} 失败: {e}", flush=True)
        client.close()
        return
    upstream.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    # 把已读到的请求头原样转发
    try:
        upstream.sendall(head)
    except OSError:
        client.close()
        upstream.close()
        return

    t1 = threading.Thread(target=pump, args=(client, upstream), daemon=True)
    t2 = threading.Thread(target=pump, args=(upstream, client), daemon=True)
    t1.start()
    t2.start()
    t1.join()
    t2.join()
    client.close()
    upstream.close()


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        srv.bind((LISTEN_HOST, LISTEN_PORT))
    except OSError as e:
        print(f"[proxy] 端口 {LISTEN_PORT} 绑定失败: {e}", flush=True)
        sys.exit(1)
    srv.listen(32)
    print(f"[proxy] 本地代理已启动 http://{LISTEN_HOST}:{LISTEN_PORT}/", flush=True)
    print(f"[proxy]   HTTP -> {ESP_HOST}:{HTTP_PORT}  |  WS -> {ESP_HOST}:{WS_PORT}", flush=True)
    while True:
        try:
            client, _ = srv.accept()
        except OSError:
            break
        threading.Thread(target=handle, args=(client,), daemon=True).start()


if __name__ == "__main__":
    main()
