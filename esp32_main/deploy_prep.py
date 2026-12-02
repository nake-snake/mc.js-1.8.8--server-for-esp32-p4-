# -*- coding: utf-8 -*-
"""准备 SD 卡部署文件：注入服务器配置 + gzip 压缩客户端资源"""
import gzip
import os
import shutil

SRC = r"C:\esp32_test\mcjs_client\1.8.8"
DST = r"C:\esp32_test\mcjs_sdcard\mcjs_client\1.8.8"
os.makedirs(DST, exist_ok=True)

# 1. index.html：在 relays 数组后注入 servers 配置
with open(os.path.join(SRC, "index.html"), "r", encoding="utf-8") as f:
    html = f.read()

if "servers:" in html:
    print("index.html OK (已含动态 servers 配置，无需注入)")
else:
    marker = "\t\t\t\t\t\t]\n\t\t\t\t\t};"
    inject = (
        "\t\t\t\t\t\t],\n"
        "\t\t\t\t\t\tservers: [\n"
        "\t\t\t\t\t\t\t{ addr: (location.protocol==='https:'?'wss://':'ws://')+location.hostname+(location.protocol==='https:'?'':':8081')+'/', name: \"ESP32-P4 MC \\u670d\\u52a1\\u5668\" }\n"
        "\t\t\t\t\t\t]\n"
        "\t\t\t\t\t};"
    )
    assert marker in html, "index.html 结构不匹配，未找到 relays 结尾"
    html = html.replace(marker, inject, 1)
    print("index.html OK (注入动态 servers 配置)")

with open(os.path.join(DST, "index.html"), "w", encoding="utf-8") as f:
    f.write(html)

# 2. gzip 压缩大文件
for name, ctype in (("classes.js", "application/javascript"), ("assets.epk", "application/octet-stream")):
    src = os.path.join(SRC, name)
    dst = os.path.join(DST, name + ".gz")
    if os.path.exists(src):
        with open(src, "rb") as f:
            data = f.read()
        with open(dst, "wb") as f:
            f.write(gzip.compress(data, compresslevel=9))
        print("{}: {} -> {} bytes (gzip)".format(name, len(data), os.path.getsize(dst)))
    else:
        print("WARN: 缺 {}".format(src))

# 3. 清单
print("\n--- 部署清单 (拷到 SD 卡根目录) ---")
total = 0
for root, _, files in os.walk(r"C:\esp32_test\mcjs_sdcard"):
    for fn in files:
        fp = os.path.join(root, fn)
        sz = os.path.getsize(fp)
        total += sz
        print("  {}\\{}  ({:.1f} KB)".format(root.replace("C:\\esp32_test\\mcjs_sdcard", "sdcard"), fn, sz / 1024))
print("  合计 {:.1f} MB".format(total / 1024 / 1024))
