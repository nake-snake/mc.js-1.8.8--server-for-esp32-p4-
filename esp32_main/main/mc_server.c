/*
 * mc_server.c - ESP32-P4 网页版 Minecraft 1.8.8 服务器主机
 *
 *   启动顺序：SD 卡 → 世界 → WiFi → HTTP(80 客户端托管) → WebSocket(8081 游戏) → 游戏任务
 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "driver/uart.h"

#include "mc_wifi.h"
#include "mc_save.h"
#include "mc_world188.h"
#include "mc_http.h"
#include "mc_ws.h"
#include "mc_proto.h"
#include "mc_publicip.h"

static const char *TAG = "mc_server";

#define GAME_TICK_MS    50

static void game_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "游戏任务启动");
    /* 栈水位监控：世界扩大 + 生物 AI + 掉落物物理后 tick 调用链很深，
     * 栈不足会触发 ESP32 panic 重启（表现为“进服后随机崩溃退出”）。 */
    uint32_t last_wm_log = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(GAME_TICK_MS));
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
        mc_proto_tick(now);
        if (now - last_wm_log >= 30000) {
            last_wm_log = now;
            UBaseType_t wm = uxTaskGetStackHighWaterMark(NULL);
            ESP_LOGI(TAG, "game 任务栈剩余 %u 字节", (unsigned)wm * sizeof(StackType_t));
            if (wm < 512) {
                ESP_LOGE(TAG, "game 任务栈即将耗尽，可能在复杂场景重启！");
            }
        }
    }
}

/* 串口命令监听：输入 r 重置地形与所有玩家背包
 *
 * 说明：UART0 由 console VFS 接管（未安装 FreeRTOS UART driver），
 * 因此不能用 uart_read_bytes()，否则每轮都报 "uart driver error" 刷屏。
 * 这里用 getchar() 走 newlib stdio，但必须每轮 vTaskDelay 主动让出 CPU，
 * 否则无数据时 stdio 忙等会饿死 IDLE 任务触发 task_wdt 重启。
 * 任务本身也已绑 CPU1 + 最低优先级，且 IDLE 看门狗已关闭，三重保险。 */
static void console_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "串口监听已启动：输入 r 重置地形+背包");
    int c;
    while (1) {
        c = getchar();
        if (c == 'r' || c == 'R') {
            ESP_LOGW(TAG, "收到串口命令 r：重置地形与背包");
            mc_world_reset();
            mc_proto_reset_inventories();
            ESP_LOGI(TAG, "重置完成，请玩家重新进服");
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== ESP32-P4 MCJS 服务器启动 ===");
    /* 打印上次重启原因：0=普通上电/软件重启, 1=外部复位, 2=掉电,
     * 3=软件复位, 4=看门狗, 5=栈溢出/异常 panic —— 便于定位“随机崩溃退出” */
    ESP_LOGI(TAG, "上次复位原因=%d (%s)", (int)esp_reset_reason(),
             esp_reset_reason() == ESP_RST_PANIC ? "PANIC/栈溢出" :
             esp_reset_reason() == ESP_RST_TASK_WDT ? "任务看门狗" :
             esp_reset_reason() == ESP_RST_INT_WDT ? "中断看门狗" :
             esp_reset_reason() == ESP_RST_BROWNOUT ? "欠压" : "正常");

    /* 1. SD 卡 */
    if (mc_save_init()) {
        ESP_LOGI(TAG, "SD 卡就绪");
    } else {
        ESP_LOGW(TAG, "SD 卡不可用：客户端文件与存档将缺失（仅启动 WS 服务）");
    }

    /* 2. 世界（从 SD 加载存档） */
    mc_world_init();
    mc_world_load_save();
    ESP_LOGI(TAG, "世界就绪：出生点 (%d, %d, %d)",
             mc_world_spawn_x(), mc_world_spawn_y(), mc_world_spawn_z());

    /* 3. WiFi（阻塞等待，最多 60s） */
    bool wifi_ok = mc_wifi_init();
    ESP_LOGI(TAG, "WiFi %s", wifi_ok ? "已连接" : "连接超时（服务仍启动）");

    /* 4. HTTP 客户端托管 */
    mc_http_server_start();

    /* 5. WebSocket 游戏端口 */
    mc_ws_server_start();

    /* 6. 协议核心 */
    mc_proto_init();

    /* 7. 游戏任务（栈加大到 24KB：生物 AI/掉落物物理/区块广播调用链深，
     *    4096 时复杂场景栈溢出 → ESP32 panic 重启 = 客户端“崩溃退出”） */
    xTaskCreatePinnedToCore(game_task, "mc_game", 24576, NULL, 5, NULL, 1);

    /* 8. 串口命令监听（r 重置地形+背包）
     *    绑到 CPU1 + 最低优先级，避免占用 CPU0 的 IDLE0 看门狗任务。 */
    xTaskCreatePinnedToCore(console_task, "mc_console", 4096, NULL, 1, NULL, 1);

    /* 9. 公网 IP 查询（异步， WiFi 连上后 3 秒执行，不阻塞启动） */
    if (wifi_ok) mc_publicip_start();

    ESP_LOGI(TAG, "=== 启动完成 ===");
    if (wifi_ok) {
        char ip[32];
        esp_ip4_addr_t a = mc_wifi_get_ip();
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a));
        ESP_LOGI(TAG, "浏览器打开: http://%s/1.8.8/  (游戏端口 ws://%s:8081/)", ip, ip);
    }
}
