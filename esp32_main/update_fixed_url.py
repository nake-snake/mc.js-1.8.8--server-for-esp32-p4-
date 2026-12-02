"""
update_fixed_url.py - 把当前隧道地址写入 Cloudflare KV（供固定入口使用）

用法：update_fixed_url.py <隧道地址，如 https://xxx.trycloudflare.com>
若未配置过固定地址（无 fixed_config.json），静默退出，不影响普通联机。
"""
import json
import os
import sys
import urllib.request
import urllib.error

BASE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(BASE, "fixed_config.json")


def update(origin):
    if len(sys.argv) < 2:
        return
    origin = sys.argv[1].strip()
    if not os.path.isfile(CONFIG):
        return   # 未配置固定地址，正常退出
    try:
        with open(CONFIG, encoding="utf-8") as f:
            cfg = json.load(f)
        token = cfg["token"]
        account = cfg["account"]
        kv = cfg["kv_id"]
        body = origin.encode()
        req = urllib.request.Request(
            f"https://api.cloudflare.com/client/v4/accounts/{account}/storage/kv/namespaces/{kv}/values/origin",
            data=body, method="PUT",
            headers={"Authorization": f"Bearer {token}",
                     "Content-Type": "text/plain"})
        with urllib.request.urlopen(req, timeout=20) as r:
            r.read()
        print(f"[固定地址] 已更新入口指向 {origin}", flush=True)
    except Exception as e:
        print(f"[固定地址] 更新失败（不影响本次联机）：{e}", flush=True)


if __name__ == "__main__":
    update(sys.argv[1] if len(sys.argv) > 1 else "")
