# -*- coding: utf-8 -*-
"""修复 patch19 误伤：恢复 mc_ws_send_text 原始逻辑"""
import io

p = 'main/mc_ws.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ws big send FAIL len=%d fd=%d (%s), retry", (int)len, c->fd, esp_err_to_name(ret));
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    }
    if (len > 1024) {
        ESP_LOGI(TAG, "ws send %s len=%d fd=%d", ret == ESP_OK ? "OK" : "FAIL", (int)len, c->fd);
    }
"""
new = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);
        }
    }
"""
assert old in s, 'mc_ws_send_text pattern not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws_send_text restored')

# 确认 mc_ws_send_binary 仍保留 patch19 日志
assert 'ws big send FAIL' in s and 'len > 1024' in s
print('[OK] mc_ws_send_binary keeps diagnostic logs')
