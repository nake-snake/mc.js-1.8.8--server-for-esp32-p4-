# -*- coding: utf-8 -*-
import io

p = r'C:\esp32_test\main\mc_ws.c'
with io.open(p, 'r', encoding='utf-8') as f:
    lines = f.readlines()

out = []
i = 0
while i < len(lines):
    l = lines[i]
    # 1) mc_ws_send_binary 失败处理：重试 1 次，仍失败只记日志不断连
    if l.strip().startswith('esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);'):
        out.append(l)
        i += 1
        # 跳过原 if (ret != ESP_OK) { ... } 块（3 行）
        # 原块:
        #     if (ret != ESP_OK) {
        #         ESP_LOGW(...);
        #         mc_ws_close_client(c);
        #     }
        # 替换为重试逻辑
        while i < len(lines) and not lines[i].strip().startswith('}'):
            i += 1
        # 现在 i 指向 if 块结束的 '}'
        i += 1  # 跳过 '}'
        out.append('    if (ret != ESP_OK) {\n')
        out.append('        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */\n')
        out.append('        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);\n')
        out.append('        if (ret != ESP_OK) {\n')
        out.append('            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);\n')
        out.append('        }\n')
        out.append('    }\n')
        continue
    # 2) send_wait_timeout 10 -> 60
    if 'cfg.send_wait_timeout = 10;' in l:
        out.append('    cfg.send_wait_timeout = 60;\n')
        i += 1
        continue
    out.append(l)
    i += 1

with io.open(p, 'w', encoding='utf-8') as f:
    f.writelines(out)
print('patched mc_ws.c')
