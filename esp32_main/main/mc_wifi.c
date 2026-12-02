/*
 * mc_wifi.c - WiFi STA
 *   ESP32-P4 本身无 WiFi，通过板载 ESP32-C6（SDIO, esp_hosted/esp_wifi_remote）提供标准 esp_wifi API。
 */
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_wifi_remote.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi_netif.h"
#include "esp_wifi_default.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "mc_wifi.h"

static const char *TAG = "mc_wifi";

/* ===== 修改这里的 WiFi 账号密码 ===== */
#define WIFI_SSID   "你的WiFi账号"
#define WIFI_PASS   "你的WiFi密码"
#define WIFI_CONNECT_TIMEOUT_MS   (60 * 1000)

static SemaphoreHandle_t s_connected = NULL;
static esp_ip4_addr_t s_ip = { 0 };
static esp_netif_t *s_sta_netif = NULL;
static bool s_rx_registered = false;
static volatile int s_start_evt = 0;

static void wifi_scan_dump(void);

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* 根因：esp_netif_create_default_wifi_sta() 会注册 wifi 默认事件处理器
           （wifi_default_action_sta_start），C6 会把 WIFI_EVENT_STA_START 转发两次，
           默认处理器对同一个 netif 执行两次 esp_netif_action_start → esp_netif_start
           → 第二次 netif_add 触发 "netif already added" 断言崩溃。
           修复：不再创建"默认"netif，改为手动创建 netif（不注册默认处理器），
           并在第一个 STA_START 里手动执行唯一一次 esp_netif_action_start（add#1）。
           后续重复 STA_START 直接跳过，不会再有第二次 add。 */
        s_start_evt++;
        if (s_sta_netif == NULL) {
            esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_WIFI_STA();
            s_sta_netif = esp_netif_new(&ncfg);
            if (s_sta_netif != NULL) {
                if (esp_netif_attach_wifi_station(s_sta_netif) == ESP_OK) {
                    /* 补齐 wifi_start() 默认动作里缺的两步：
                       1) 设置 netif MAC（全 0 时 DHCP 源 MAC 无效，收不到 offer）
                       2) esp_netif_action_start → esp_netif_start（唯一一次 add） */
                    wifi_netif_driver_t drv = esp_netif_get_io_driver(s_sta_netif);
                    uint8_t mac[6];
                    if (drv != NULL && esp_wifi_get_if_mac(drv, mac) == ESP_OK) {
                        esp_netif_set_mac(s_sta_netif, mac);
                        ESP_LOGI(TAG, "netif MAC %02X:%02X:%02X:%02X:%02X:%02X",
                                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
                    } else {
                        ESP_LOGW(TAG, "获取 WiFi MAC 失败");
                    }
                    esp_netif_action_start(s_sta_netif, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);
                    ESP_LOGI(TAG, "STA netif 已手动创建并 start（唯一一次 add）");
                } else {
                    ESP_LOGE(TAG, "STA netif attach 失败");
                    esp_netif_destroy(s_sta_netif);
                    s_sta_netif = NULL;
                }
            }
        } else {
            ESP_LOGW(TAG, "STA_START 重复事件 #%d，跳过（netif 已 start）", s_start_evt);
            return;
        }
        ESP_LOGI(TAG, "STA 启动，连接 %s ...", WIFI_SSID);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        if (s_sta_netif != NULL && !s_rx_registered) {
            wifi_netif_driver_t drv = esp_netif_get_io_driver(s_sta_netif);
            if (drv != NULL &&
                esp_wifi_register_if_rxcb(drv, esp_netif_receive, s_sta_netif) == ESP_OK) {
                s_rx_registered = true;
                ESP_LOGI(TAG, "rxcb 已注册");
            }
            esp_netif_action_connected(s_sta_netif, WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, data);
        }
        ESP_LOGI(TAG, "已关联 AP，等待 IP...");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "WiFi 断开 (reason=%d)，重连中...", e->reason);
        if (s_sta_netif != NULL) {
            esp_netif_action_disconnected(s_sta_netif, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, data);
        }
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        if (s_sta_netif != NULL) {
            esp_netif_action_got_ip(s_sta_netif, IP_EVENT, IP_EVENT_STA_GOT_IP, data);
        }
        s_ip = e->ip_info.ip;
        ESP_LOGI(TAG, "WiFi 已连接，IP: " IPSTR, IP2STR(&s_ip));
        xSemaphoreGive(s_connected);
    }
}

static void nvs_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

bool mc_wifi_init(void)
{
    nvs_init();

    s_connected = xSemaphoreCreateBinary();
    if (s_connected == NULL) {
        return false;
    }

    /* 初始化顺序：esp_netif_init → 事件循环 → esp_wifi_init（remote 重定向到 C6）
       → 事件注册 → esp_wifi_start()。
       STA netif 不在 init 里创建，推迟到 WIFI_EVENT_STA_START 事件中手动创建，
       并绕开 esp_netif_create_default_wifi_sta() 注册的 wifi 默认事件处理器
       （它会在 C6 转发的两个 STA_START 事件上对同一 netif 重复 esp_netif_start
       导致 "netif already added" 断言崩溃）。 */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    /* C 字符串赋值，避免编译告警 */
    memcpy(wifi_config.sta.ssid, WIFI_SSID, strlen(WIFI_SSID));
    memcpy(wifi_config.sta.password, WIFI_PASS, strlen(WIFI_PASS));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "等待连接 %s ...", WIFI_SSID);
    bool ok = (xSemaphoreTake(s_connected, pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS)) == pdTRUE);
    if (!ok) {
        ESP_LOGW(TAG, "WiFi 连接超时（%dms）", WIFI_CONNECT_TIMEOUT_MS);
        wifi_scan_dump();       /* 诊断：扫描周边 AP */
    }
    return ok;
}

esp_ip4_addr_t mc_wifi_get_ip(void)
{
    return s_ip;
}

/* 扫描并打印周边 AP（诊断信号问题） */
static void wifi_scan_dump(void)
{
    ESP_LOGI(TAG, "开始扫描周边 WiFi ...");
    esp_wifi_scan_start(NULL, true);
    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > 30) {
        num = 30;
    }
    wifi_ap_record_t *recs = heap_caps_malloc(num * sizeof(wifi_ap_record_t), MALLOC_CAP_DEFAULT);
    if (recs == NULL) {
        ESP_LOGW(TAG, "扫描缓冲分配失败");
        return;
    }
    esp_err_t ret = esp_wifi_scan_get_ap_records(&num, recs);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "读取扫描结果失败 (%s)", esp_err_to_name(ret));
        free(recs);
        return;
    }
    ESP_LOGI(TAG, "共发现 %d 个 AP:", num);
    for (int i = 0; i < num; i++) {
        ESP_LOGI(TAG, "  [%2d] %-32s ch=%2d rssi=%4d auth=%d",
                 i, recs[i].ssid, recs[i].primary, recs[i].rssi, recs[i].authmode);
    }
    for (int i = 0; i < num; i++) {
        if (strcmp((char *)recs[i].ssid, WIFI_SSID) == 0) {
            ESP_LOGI(TAG, "目标 '%s' 信号强度 %d dBm", WIFI_SSID, recs[i].rssi);
            free(recs);
            return;
        }
    }
    ESP_LOGW(TAG, "扫描结果中没有 '%s'，请确认路由器名称/是否开启 2.4G", WIFI_SSID);
    free(recs);
}
