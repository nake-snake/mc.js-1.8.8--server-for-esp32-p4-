# -*- coding: utf-8 -*-
"""patch19：加发送诊断日志——send_chunk 打印 dlen；mc_ws_send_binary 大包(>1KB)打印发送结果"""
import io

# 1) mc_proto.c send_chunk：打印 dlen
p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    if (dlen < 0) {
        ESP_LOGE(TAG, "区块 (%d,%d) 序列化失败，跳过", cx, cz);
        return;
    }
"""
new = """    if (dlen < 0) {
        ESP_LOGE(TAG, "区块 (%d,%d) 序列化失败，跳过", cx, cz);
        return;
    }
    ESP_LOGI(TAG, "chunk (%d,%d) dlen=%d bitmask=0x%x", cx, cz, dlen, bitmask);
"""
assert old in s, 'mc_proto.c pattern not found'
s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_proto.c: send_chunk dlen log')

# 2) mc_ws.c mc_ws_send_binary：大包打印结果
p = 'main/mc_ws.c'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);
        }
    }
"""
new = """    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ws big send FAIL len=%d fd=%d (%s), retry", (int)len, c->fd, esp_err_to_name(ret));
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    }
    if (len > 1024) {
        ESP_LOGI(TAG, "ws send %s len=%d fd=%d", ret == ESP_OK ? "OK" : "FAIL", (int)len, c->fd);
    }
"""
assert old in s, 'mc_ws.c pattern not found'
s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws.c: big-frame send result log')
