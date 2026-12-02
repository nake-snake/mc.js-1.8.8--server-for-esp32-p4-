# -*- coding: utf-8 -*-
"""patch17：TCP 发送缓冲/窗口 5760 -> 49152；spawn chunk 间隔 50ms -> 150ms"""
import io

def patch_file(path, pairs):
    s = io.open(path, encoding='utf-8', errors='replace').read()
    for old, new in pairs:
        if old not in s:
            print(f'[WARN] NOT FOUND in {path}: {old}')
            continue
        s = s.replace(old, new)
        print(f'[OK] {old} -> {new}')
    io.open(path, 'w', encoding='utf-8', newline='').write(s)

# 1) sdkconfig：TCP 缓冲/窗口
patch_file('sdkconfig', [
    ('CONFIG_LWIP_TCP_SND_BUF_DEFAULT=5760', 'CONFIG_LWIP_TCP_SND_BUF_DEFAULT=49152'),
    ('CONFIG_LWIP_TCP_WND_DEFAULT=5760', 'CONFIG_LWIP_TCP_WND_DEFAULT=49152'),
])

# 2) mc_proto.c：spawn chunk 发送节奏 50 -> 150ms
patch_file('main/mc_proto.c', [
    ('vTaskDelay(pdMS_TO_TICKS(50));', 'vTaskDelay(pdMS_TO_TICKS(150));'),
])
print('done')
