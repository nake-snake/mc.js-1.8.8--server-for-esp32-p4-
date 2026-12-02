# -*- coding: utf-8 -*-
"""patch19 重做（干净版）：
   mc_ws_send_binary -> 带大包诊断日志
   mc_ws_send_text   -> 保持原始逻辑
"""
import io

p = 'main/mc_ws.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# 1) mc_ws_send_text：恢复原始（错误版 -> 原始版）
old_text = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ws big send FAIL len=%d fd=%d (%s), retry", (int)len, c->fd, esp_err_to_name(ret));
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    }
    if (len > 1024) {
        ESP_LOGI(TAG, "ws send %s len=%d fd=%d", ret == ESP_OK ? "OK" : "FAIL", (int)len, c->fd);
    }
"""
new_text = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);
        }
    }
"""
assert old_text in s, 'text bad version not found'
s = s.replace(old_text, new_text, 1)

# 2) mc_ws_send_binary：原始版 -> 诊断版
old_bin = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);
        }
    }
"""
new_bin = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ws big send FAIL len=%d fd=%d (%s), retry", (int)len, c->fd, esp_err_to_name(ret));
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    }
    if (len > 1024) {
        ESP_LOGI(TAG, "ws send %s len=%d fd=%d", ret == ESP_OK ? "OK" : "FAIL", (int)len, c->fd);
    }
"""
assert old_bin in s, 'binary original not found'
s = s.replace(old_bin, new_bin, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] text restored, binary has diag logs')
# 校验：text 无 len 引用（除 f.len/strlen），binary 有 len 日志
import re
m = re.findall(r'\(int\)len', s)
print('(int)len occurrences:', len(m), '(expect 3: 2 in FAIL log + 1 in OK log of binary)')
