/*
 * mc_ws.c - WebSocket 服务器
 *   基于 esp_http_server 的 WebSocket 支持（RFC6455 升级 + 帧收发）。
 *   URI "/" 监听 8081；GET 完成升级，之后每个帧触发 handler 分发。
 *   服务器→客户端使用 httpd_ws_send_frame_async（可在游戏任务调用）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_http_server.h"

#include "mc_ws.h"

static const char *TAG = "mc_ws";

#define WS_PORT         8081
#define RECV_BUF_SIZE   4096
#define TX_BUF_SIZE     (64 * 1024)     /* chunk 数据可达 ~43KB */

mc_client_t mc_ws_clients[MC_WS_MAX_CLIENTS];

static httpd_handle_t s_ws_httpd = NULL;

/* ---------------- client 管理 ---------------- */
static mc_client_t *find_client_by_fd(int fd)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && mc_ws_clients[i].fd == fd) {
            return &mc_ws_clients[i];
        }
    }
    return NULL;
}

/* 为新连接分配 client（fd 冲突时复用并重置） */
static mc_client_t *acquire_client(int fd)
{
    mc_client_t *c = find_client_by_fd(fd);
    if (c) {
        ESP_LOGW(TAG, "fd %d 复用，重置旧连接状态", fd);
        if (c->state == CS_MC_PLAY && c->username[0]) {
            mc_proto_client_closed(c);
        }
        c->active = false;
        c->fd = -1;
    }
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (!mc_ws_clients[i].active) {
            c = &mc_ws_clients[i];
            memset(c, 0, sizeof(*c));
            c->fd = fd;
            c->active = true;
            c->state = CS_EAGLER;
            c->tx_buf = heap_caps_malloc(TX_BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!c->tx_buf) {
                c->tx_buf = malloc(TX_BUF_SIZE);
            }
            c->tx_cap = TX_BUF_SIZE;
            return c;
        }
    }
    ESP_LOGW(TAG, "连接数已达上限 %d", MC_WS_MAX_CLIENTS);
    return NULL;
}

static void release_client(mc_client_t *c)
{
    if (!c->active) return;
    if (c->state == CS_MC_PLAY) {
        mc_proto_client_closed(c);
    } else if (c->state == CS_EAGLER && c->username[0]) {
        /* 握手中途断开 */
    }
    if (c->tx_buf) {
        free(c->tx_buf);
        c->tx_buf = NULL;
    }
    c->active = false;
    c->fd = -1;
    c->state = CS_CLOSED;
}

/* ---------------- 发送 ---------------- */
void mc_ws_send_binary(mc_client_t *c, const uint8_t *data, size_t len)
{
    if (!c || !c->active || c->fd < 0) return;
    if (!s_ws_httpd) return;

    httpd_ws_frame_t f = { 0 };
    f.type = HTTPD_WS_TYPE_BINARY;
    f.payload = (uint8_t *)data;
    f.len = len;

    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "ws big send FAIL len=%d fd=%d (%s), retry", (int)len, c->fd, esp_err_to_name(ret));
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    }
    if (len > 1024) {
        ESP_LOGI(TAG, "ws send %s len=%d fd=%d", ret == ESP_OK ? "OK" : "FAIL", (int)len, c->fd);
    }
}

void mc_ws_send_text(mc_client_t *c, const char *text)
{
    if (!c || !c->active || c->fd < 0) return;
    if (!s_ws_httpd) return;

    httpd_ws_frame_t f = { 0 };
    f.type = HTTPD_WS_TYPE_TEXT;
    f.payload = (uint8_t *)text;
    f.len = strlen(text);

    esp_err_t ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
    if (ret != ESP_OK) {
        /* 慢 WiFi 下大包可能超时：重试一次，仍失败只记录，不断连 */
        ret = httpd_ws_send_frame_async(s_ws_httpd, c->fd, &f);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "send frame fail (%s) fd=%d, keep conn", esp_err_to_name(ret), c->fd);
        }
    }
}

void mc_ws_close_client(mc_client_t *c)
{
    if (!c || !c->active) return;
    if (s_ws_httpd && c->fd >= 0) {
        httpd_sess_trigger_close(s_ws_httpd, c->fd);
    }
    release_client(c);
}

/* ---------------- 帧分发 ---------------- */
static void dispatch_frame(mc_client_t *c, uint8_t type, const uint8_t *data, size_t len)
{
    if (c->state == CS_EAGLER) {
        mc_eagler_on_binary(c, data, len);
    } else if (c->state == CS_MC_LOGIN || c->state == CS_MC_PLAY) {
        mc_proto_on_packet(c, data, len);
    }
}

/* ---------------- WS URI handler ---------------- */
static esp_err_t ws_uri_handler(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);

    /* 注意：WS 升级请求（GET+Upgrade）时 httpd 内部完成 101，
       不会调用本 handler（httpd_uri.c: "do not call the uri->handler"）。
       所以 client 在首个数据帧到达时建立。 */
    mc_client_t *c = find_client_by_fd(fd);
    if (!c) {
        c = acquire_client(fd);
        if (!c) {
            ESP_LOGW(TAG, "fd=%d 建立 client 失败", fd);
            return ESP_FAIL;
        }
        ESP_LOGI(TAG, "新 WebSocket 连接 fd=%d（首帧建立）", fd);
    }

    httpd_ws_frame_t frame = { 0 };
    uint8_t *buf = malloc(RECV_BUF_SIZE);
    if (!buf) {
        mc_ws_close_client(c);
        return ESP_FAIL;
    }

    frame.payload = buf;
    frame.len = 0;

    esp_err_t ret = httpd_ws_recv_frame(req, &frame, RECV_BUF_SIZE);
    if (ret == ESP_ERR_TIMEOUT) {
        /* 关键修复：recv 超时 != 断线。
         * 玩家进入游戏后若静止不动，十几秒都不会有上行帧，
         * httpd_ws_recv_frame 会等到 recv_wait_timeout 后返回超时。
         * 旧代码在这里 release_client()，导致“进服约 15 秒必掉”。
         * 正确做法：保持连接、不释放 client，等下一帧数据到达。 */
        ESP_LOGD(TAG, "fd=%d recv 超时（暂无上行帧），保持连接", fd);
        free(buf);
        return ESP_OK;
    }
    if (ret != ESP_OK) {
        ESP_LOGI(TAG, "连接 fd=%d 关闭 (recv: %s)", fd, esp_err_to_name(ret));
        free(buf);
        release_client(c);
        return ESP_FAIL;
    }

    switch (frame.type) {
    case HTTPD_WS_TYPE_BINARY:
        dispatch_frame(c, 0x02, frame.payload, frame.len);
        break;
    case HTTPD_WS_TYPE_TEXT:
        /* Eaglercraft 使用二进制帧；文本帧关闭 */
        ESP_LOGW(TAG, "收到意外文本帧，断开 fd=%d", fd);
        mc_ws_close_client(c);
        break;
    case HTTPD_WS_TYPE_PING: {
        httpd_ws_frame_t pong = { 0 };
        pong.type = HTTPD_WS_TYPE_PONG;
        pong.payload = frame.payload;
        pong.len = frame.len;
        httpd_ws_send_frame(req, &pong);
        break;
    }
    case HTTPD_WS_TYPE_CLOSE:
        ESP_LOGI(TAG, "客户端请求关闭 fd=%d", fd);
        free(buf);
        release_client(c);
        return ESP_OK;
    default:
        break;
    }

    free(buf);
    return ESP_OK;
}

/* ---------------- 启动 ---------------- */
bool mc_ws_server_start(void)
{
    memset(mc_ws_clients, 0, sizeof(mc_ws_clients));

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = WS_PORT;
    /* HTTP(80) 的 httpd 已占用默认控制端口 32768，第二个 httpd 必须换端口，
       否则 ctrl socket 绑定 127.0.0.1:32768 冲突 → httpd_server_init 失败 (errno 112) */
    cfg.ctrl_port = WS_PORT + 1;
    cfg.max_open_sockets = MC_WS_MAX_CLIENTS + 2;
    cfg.max_uri_handlers = 4;
    /* recv 超时只表示"暂时没有上行帧"，不是断线；这里仅作内部唤醒周期。
     * 调大到 30s 避免静止玩家频繁触发空 recv，真正断线由 TCP 关闭事件处理。 */
    cfg.recv_wait_timeout = 30;
    cfg.send_wait_timeout = 60;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    /* 登录流程（enter_login → 9 区块 ~380KB）在 httpd 任务上下文同步执行，
       默认栈 4096 会 Stack protection fault，加大到 32K */
    cfg.stack_size = 32768;

    if (httpd_start(&s_ws_httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "WS 服务器启动失败（端口 %d）", WS_PORT);
        return false;
    }

    static const httpd_uri_t ws_uri = {
        .uri       = "/",
        .method    = HTTP_GET,
        .handler   = ws_uri_handler,
        .user_ctx  = NULL,
        .is_websocket = true,
        .handle_ws_control_frames = true,
        .supported_subprotocol = NULL,
    };
    if (httpd_register_uri_handler(s_ws_httpd, &ws_uri) != ESP_OK) {
        ESP_LOGE(TAG, "注册 WS URI 失败");
        httpd_stop(s_ws_httpd);
        s_ws_httpd = NULL;
        return false;
    }

    ESP_LOGI(TAG, "WebSocket 服务器已启动：ws://0.0.0.0:%d/", WS_PORT);
    return true;
}
