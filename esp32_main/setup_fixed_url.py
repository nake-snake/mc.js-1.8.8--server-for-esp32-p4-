"""
setup_fixed_url.py - 一次性配置永久固定短地址（Cloudflare Workers + KV）

前提：先注册 Cloudflare 账号，拿到 API Token（Edit Cloudflare Workers 模板）
和 Account ID。详见同目录《固定地址配置说明.md》。

这个脚本会：
  1. 创建 KV 命名空间（存当前隧道地址）
  2. 部署一个 Worker 作为固定入口，把请求转发到当前隧道地址
  3. 把配置写到 fixed_config.json

原理：worker.dev 域名永久固定 → 每次隧道地址变化只需更新 KV →
朋友永远访问同一个 worker 地址，不用每次换链接。
"""
import json
import os
import sys
import urllib.request
import urllib.error

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except (AttributeError, ValueError):
    pass

BASE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(BASE, "fixed_config.json")
API = "https://api.cloudflare.com/client/v4"

# Worker 脚本：从 KV 读当前隧道域名，把请求转发过去（支持 HTTP 与 WebSocket）
WORKER_SCRIPT = r'''
addEventListener('fetch', event => {
  event.respondWith(handle(event.request));
});

async function handle(request) {
  const origin = await CURRENT_ORIGIN.get('origin');
  if (!origin) {
    return new Response('服务器尚未启动，请稍后再试。', { status: 503 });
  }
  const url = new URL(request.url);
  const target = origin.replace(/\/$/, '') + url.pathname + url.search;
  const headers = new Headers(request.headers);
  headers.set('Host', new URL(origin).host);
  return fetch(target, {
    method: request.method,
    headers: headers,
    body: request.body,
    redirect: 'follow'
  });
}
'''


def api(method, path, token, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(
        API + path, data=data, method=method,
        headers={"Authorization": f"Bearer {token}",
                 "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        detail = e.read().decode(errors="replace")[:500]
        raise RuntimeError(f"API {method} {path} 失败 HTTP {e.code}: {detail}")


def main():
    print("=== 配置永久固定地址 ===")
    print("（需要先注册 Cloudflare，详见《固定地址配置说明.md》）\n")
    token = input("粘贴 API Token: ").strip()
    account = input("粘贴 Account ID: ").strip()
    if not token or not account:
        print("Token 和 Account ID 都不能为空。")
        sys.exit(1)

    # 1) 创建 KV 命名空间
    print("\n[1/3] 创建 KV 命名空间 ...")
    r = api("POST", f"/accounts/{account}/storage/kv/namespaces", token,
            {"title": "mc-tunnel-origin"})
    ns_id = r["result"]["id"]

    # 2) 部署 Worker（先传脚本，命名 mc-link-<随机>)
    print("[2/3] 部署 Worker 入口 ...")
    import random
    import string
    suffix = ''.join(random.choice(string.ascii_lowercase + string.digits) for _ in range(5))
    worker_name = "mc-link-" + suffix
    script = WORKER_SCRIPT.replace("CURRENT_ORIGIN", "mc_origin_" + suffix)
    # 用 multipart 上传带 KV binding 的 worker
    import uuid
    boundary = "----wb" + uuid.uuid4().hex
    binding = {"name": "mc_origin_" + suffix, "namespace_id": ns_id}
    parts = []
    parts.append(f"--{boundary}\r\nContent-Disposition: form-data; name=\"worker.js\"; filename=\"worker.js\"\r\nContent-Type: application/javascript\r\n\r\n{script}\r\n".encode())
    parts.append(f"--{boundary}\r\nContent-Disposition: form-data; name=\"bindings\"; filename=\"bindings.json\"\r\nContent-Type: application/json\r\n\r\n{json.dumps({'kv_namespaces': [binding]})}\r\n".encode())
    parts.append(f"--{boundary}--\r\n".encode())
    body = b"".join(parts)
    req = urllib.request.Request(
        f"{API}/accounts/{account}/workers/scripts/{worker_name}",
        data=body, method="PUT",
        headers={"Authorization": f"Bearer {token}",
                 "Content-Type": f"multipart/form-data; boundary={boundary}"})
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            resp.read()
    except urllib.error.HTTPError as e:
        raise RuntimeError(f"部署 Worker 失败 HTTP {e.code}: {e.read().decode(errors='replace')[:500]}")

    # 3) 查 workers.dev 子域
    print("[3/3] 查询固定地址 ...")
    sub = api("GET", f"/accounts/{account}/workers/subdomain", token)["result"]["subdomain"]
    fixed = f"https://{worker_name}.{sub}.workers.dev/1.8.8/"

    with open(CONFIG, "w", encoding="utf-8") as f:
        json.dump({"token": token, "account": account, "kv_id": ns_id,
                   "worker": worker_name, "kv_binding": "mc_origin_" + suffix,
                   "fixed_url": fixed}, f, indent=2)

    print("\n" + "#" * 70)
    print(f"#  固定访问地址（永久不变）：{fixed}")
    print("#  已写入 fixed_config.json")
    print("#  以后每次运行 一键跨网联机.bat 会自动把新隧道地址更新到这个入口")
    print("#" * 70)


if __name__ == "__main__":
    main()
