/*
 * mc_wifi.h - WiFi STA（经板载 ESP32-C6，esp_hosted/esp_wifi_remote）
 */
#pragma once

#include <stdbool.h>
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 WiFi 并连接热点（阻塞等待，内部自动重连），返回是否连接成功 */
bool mc_wifi_init(void);

/* 当前 IP（未连接为 0.0.0.0） */
esp_ip4_addr_t mc_wifi_get_ip(void);

#ifdef __cplusplus
}
#endif
