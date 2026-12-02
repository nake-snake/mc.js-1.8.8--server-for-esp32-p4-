"""
start_crossnet.py - 一键启动跨网联机（本地代理 + Cloudflare 隧道）

运行后：
  1. 启动本地代理，把网页(80)和游戏 WS(8081)合并到 127.0.0.1:8080
  2. 启动 cloudflared 快速隧道，分配一个随机 https 地址
  3. 把地址醒目打印出来，并自动：复制到剪贴板 + 写桌面文件 + 生成二维码
     发给朋友只需把桌面的 txt/二维码发过去，或直接 Ctrl+V 粘贴链接。

按 Ctrl+C 结束。快速隧道地址每次重启会变（免费限制）；
若要永久固定地址，运行 固定地址配置.py 一次，配置 Cloudflare 命名隧道。

注意：新地址刚生成有几十秒全球 DNS 生效延迟，等半分钟再发给朋友。
"""
import os
import re
import subprocess
import sys
import threading
import time

# 确保中文提示在 cmd(GBK 代码页) 下也能正常输出
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except (AttributeError, ValueError):
    pass

BASE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
PROXY = os.path.join(BASE, "mc_proxy.py")
CF = os.path.join(BASE, "cloudflared.exe")

URL_RE = re.compile(r"https://[a-zA-Z0-9-]+\.trycloudflare\.com")


def run_proxy():
    print("[启动] 本地代理 ...", flush=True)
    subprocess.run([PY, PROXY])


def share_url(url):
    """把地址复制到剪贴板、写桌面文件、生成二维码。失败不影响主流程。"""
    full = url + "/1.8.8/"
    desktop = os.path.join(os.path.expanduser("~"), "Desktop")
    if not os.path.isdir(desktop):
        desktop = BASE

    # 1) 桌面文本文件
    try:
        with open(os.path.join(desktop, "MC联机地址.txt"), "w", encoding="utf-8") as f:
            f.write("我的世界跨网联机地址（每次重启会变，重开后重新发这个）\n\n")
            f.write(full + "\n\n")
            f.write("1. 用浏览器打开上面的链接\n")
            f.write("2. 首次打开约等 30 秒（全球 DNS 生效延迟）\n")
            f.write("3. 也可扫码打开同目录下 MC联机二维码.png\n")
        print("[分享] 已写桌面文件：MC联机地址.txt", flush=True)
    except Exception as e:
        print(f"[分享] 写文件失败：{e}", flush=True)

    # 2) 剪贴板（Windows clip.exe）
    try:
        p = subprocess.Popen(["clip"], stdin=subprocess.PIPE)
        p.communicate(full.encode("utf-8"))
        print("[分享] 已复制到剪贴板，直接 Ctrl+V 粘贴发给朋友", flush=True)
    except Exception as e:
        print(f"[分享] 复制剪贴板失败：{e}", flush=True)

    # 3) 二维码（qrcode 库，装了才生成）
    try:
        import qrcode
        img = qrcode.make(full)
        img.save(os.path.join(desktop, "MC联机二维码.png"))
        print("[分享] 已生成桌面二维码：MC联机二维码.png", flush=True)
    except Exception:
        print("[分享] 未安装二维码库，跳过（剪贴板+文本文件已够用）", flush=True)

    # 4) 若配置过固定地址，把新隧道地址更新到固定入口
    updater = os.path.join(BASE, "update_fixed_url.py")
    if os.path.isfile(updater):
        try:
            subprocess.run([PY, updater, url], timeout=30)
        except Exception:
            pass


def main():
    if not os.path.isfile(CF):
        print("找不到 cloudflared.exe，请把脚本和它放在同一目录。")
        sys.exit(1)

    t = threading.Thread(target=run_proxy, daemon=True)
    t.start()
    time.sleep(1.0)

    print("[启动] Cloudflare 隧道（首次启动约需 5~10 秒）...", flush=True)
    print("=" * 70, flush=True)
    print("  等待下面的【朋友访问地址】出现，把它发给朋友即可", flush=True)
    print("=" * 70, flush=True)

    proc = None
    announced = False
    try:
        # Cloudflare 快速隧道偶发 429 限流（短时间请求太频繁），
        # 自动等待后重试，直到拿到地址。
        while not announced:
            print("[启动] 正在申请隧道地址 ...", flush=True)
            proc = subprocess.Popen(
                [CF, "tunnel", "--url", "http://127.0.0.1:8080", "--no-autoupdate"],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            got_429 = False
            for line in proc.stdout:
                line = line.rstrip()
                low = line.lower()
                if "429" in line or "provisioning failed" in low:
                    got_429 = True
                m = URL_RE.search(line)
                if m:
                    url = m.group(0)
                    print("", flush=True)
                    print("#" * 70, flush=True)
                    print(f"#  朋友访问地址：{url}/1.8.8/", flush=True)
                    print("#  已复制到剪贴板 + 写入桌面文件/二维码", flush=True)
                    print("#  把这个链接发给朋友，等 30 秒再打开", flush=True)
                    print("#" * 70, flush=True)
                    print("", flush=True)
                    share_url(url)
                    announced = True
                    break
            if got_429 and not announced:
                print("[隧道] 遇到 Cloudflare 限流(429)，等待 60 秒后自动重试 ...", flush=True)
                try:
                    proc.terminate()
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                time.sleep(60)

        # 地址已拿到，持续运行，只打印关键错误行
        for line in proc.stdout:
            line = line.rstrip()
            low = line.lower()
            if ("err" in low or "fail" in low) and "precheck" not in low:
                print("[隧道]", line, flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        if proc:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        print("\n已停止。", flush=True)


if __name__ == "__main__":
    main()
