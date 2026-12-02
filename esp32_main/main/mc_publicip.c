/*
 * mc_publicip.c - 查询公网出口 IP 并串口打印
 *
 * 说明：ESP32 在路由器 NAT 后面，自己并不知道公网 IP。
 * 这里通过向外部 HTTP 服务发起请求，让服务回显"看到我们的出口 IP"。
 * 用 HTTP（非 HTTPS）避免证书耗尽内存；多个服务依次尝试，任一成功即可。
 * 若全部失败（无公网 / CGNAT / DNS 不通），打印提示改用内网穿透。
 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_http_client.h"

#include "mc_publicip.h"

static const char *TAG = "mc_publicip";
static char s_public_ip[32] = "未获取";

/* 依次尝试的回显服务（HTTP 明文，返回内容里含公网 IP） */
static const char *s_urls[] = {
    "http://ip-api.com/json/?fields=query",  /* 返回 {"query":"1.2.3.4"} */
    "http://myip.ipip.net",                  /* 返回 当前IP：1.2.3.4 来自于：... */
    "http://ip.3322.net",                    /* 直接返回 1.2.3.4 */
    "http://icanhazip.com",                  /* 直接返回 1.2.3.4 */
};

/* 从响应文本里提取第一个合法 IPv4 地址；跳过 0.x / 127.x / 私网段 */
static bool extract_ipv4(const char *text, char *out, size_t cap)
{
    for (const char *p = text; *p; p++) {
        int a = 0, b = 0, c = 0, d = 0;
        if (sscanf(p, "%d.%d.%d.%d", &a, &b, &c, &d) == 4 &&
            a > 0 && a < 224 && b >= 0 && b <= 255 &&
            c >= 0 && c <= 255 && d > 0 && d <= 254) {
            /* 跳过私网/回环，避免把路由器分配的内网 IP 当公网 */
            if (a == 10 || a == 127 || a == 0) continue;
            if (a == 172 && b >= 16 && b <= 31) continue;
            if (a == 192 && b == 168) continue;
            if (a == 169 && b == 254) continue;
            if (a == 100 && b >= 64 && b <= 127) continue;  /* CGNAT 也提示出来 */
            snprintf(out, cap, "%d.%d.%d.%d", a, b, c, d);
            return true;
        }
    }
    return false;
}

static bool query_once(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 5000,
        .disable_auto_redirect = false,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;

    char body[512] = { 0 };
    bool ok = false;
    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        int len = esp_http_client_read(client, body, sizeof(body) - 1);
        if (len > 0) {
            body[len] = '\0';
            ok = extract_ipv4(body, s_public_ip, sizeof(s_public_ip));
        }
    }
    esp_http_client_cleanup(client);
    if (!ok) {
        ESP_LOGD(TAG, "%s 查询失败 (%s)", url, esp_err_to_name(err));
    }
    return ok;
}

static void publicip_task(void *arg)
{
    (void)arg;
    /* 等 WiFi/DNS 完全稳定再查 */
    vTaskDelay(pdMS_TO_TICKS(3000));

    bool found = false;
    for (size_t i = 0; i < sizeof(s_urls) / sizeof(s_urls[0]); i++) {
        if (query_once(s_urls[i])) { found = true; break; }
    }

    if (found) {
        ESP_LOGI(TAG, "========== 公网访问信息 ==========");
        ESP_LOGI(TAG, "公网出口 IP: %s", s_public_ip);
        ESP_LOGI(TAG, "朋友浏览器打开: http://%s/1.8.8/", s_public_ip);
        ESP_LOGI(TAG, "路由器需转发 TCP 80 与 8081 到本机局域网 IP");
        ESP_LOGI(TAG, "===================================");
    } else {
        ESP_LOGW(TAG, "========== 公网访问信息 ==========");
        ESP_LOGW(TAG, "未能获取公网 IP：可能无公网 IPv4 / CGNAT / DNS 不通");
        ESP_LOGW(TAG, "朋友跨网联机请用内网穿透或隧道（如 Cloudflare Tunnel / frp）");
        ESP_LOGW(TAG, "并确认反代把 HTTP 80 与 WebSocket 8081 都转发到本机");
        ESP_LOGW(TAG, "===================================");
    }
    vTaskDelete(NULL);
}

void mc_publicip_start(void)
{
    xTaskCreate(publicip_task, "mc_publicip", 6144, NULL, 2, NULL);
}

const char *mc_publicip_get(void)
{
    return s_public_ip;
}
