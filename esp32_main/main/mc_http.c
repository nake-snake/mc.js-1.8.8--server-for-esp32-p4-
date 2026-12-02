/*
 * mc_http.c - 客户端静态文件托管
 *
 * 文件布局（SD 卡 /sdcard/mcjs_client/1.8.8/）：
 *   index.html      入口页（含 __SERVER_ADDR__ 占位，由 ESP 动态替换）
 *   classes.js      客户端主 JS（可用 classes.js.gz 加速）
 *   assets.epk      资源包（可用 assets.epk.gz 加速）
 *   lang/           （可选）
 *
 * 规则：请求 /1.8.8/xxx → 读 /sdcard/mcjs_client/1.8.8/xxx；
 *       文件不存在时尝试 xxx.gz 并以 Content-Encoding: gzip 发送。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_http_server.h"

#include "mc_http.h"
#include "mc_wifi.h"

/* WS 游戏端口（与 mc_ws.c 保持一致） */
#define WS_PORT 8081

static const char *TAG = "mc_http";

#define HTTP_PORT      80
#define WEB_ROOT       "/sdcard/mcjs_client"
#define CHUNK_SIZE     (16 * 1024)

/* index.html 旧占位符（兼容 SD 卡里已有的 index.html）；
 * 不再注入局域网 IP，而是注入一段按当前访问地址实时计算的 JS 表达式：
 *   http 页面  → ws://当前主机:8081/
 *   https 页面 → wss://当前主机/  （配合反代/隧道）
 * 这样朋友用公网 IP、域名、隧道地址都能自动连回同一个主机。 */
#define PLACEHOLDER    "__SERVER_ADDR__"
#define PLACEHOLDER_FULL "\"ws://__SERVER_ADDR__:8081/\""
#define DYNAMIC_WS_EXPR "(location.protocol==='https:'?'wss://':'ws://')+location.hostname+(location.protocol==='https:'?'':':8081')+'/'"
#define DYNAMIC_WS_FALLBACK "\"+location.hostname+\""

static httpd_handle_t s_httpd = NULL;

/* 由 wifi 层提供 IP 字符串 */
static void get_ip_str(char *buf, size_t cap)
{
    esp_ip4_addr_t ip = mc_wifi_get_ip();
    if (ip.addr == 0) {
        snprintf(buf, cap, "192.168.4.1");
    } else {
        snprintf(buf, cap, IPSTR, IP2STR(&ip));
    }
}

/* 在内存缓冲里替换一次子串 */
static bool replace_once(char **buf, size_t *len, size_t cap,
                         const char *find, const char *repl)
{
    char *p = strstr(*buf, find);
    if (!p) return false;
    size_t fl = strlen(find), rl = strlen(repl);
    size_t off = (size_t)(p - *buf);
    if (*len - fl + rl + 1 > cap) return false;
    memmove(p + rl, p + fl, *len - off - fl + 1);
    memcpy(p, repl, rl);
    *len = *len - fl + rl;
    return true;
}

/* 发送小文件（≤64KB，读入内存后整发，用于 index.html 注入） */
static esp_err_t send_small_file(httpd_req_t *req, const char *path,
                                 const char *ctype, bool inject_ip)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        httpd_resp_send_404(req);
        return ESP_OK;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024) {
        fclose(f);
        httpd_resp_send_404(req);
        return ESP_OK;
    }

    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';

    /* 动态 WS 地址注入（index.html 专用）。
     * 优先替换整个带引号的旧写法，兼容只写占位符的旧版本。 */
    if (inject_ip) {
        size_t cap = 64 * 1024 + 1;
        if (!replace_once(&buf, &rd, cap, PLACEHOLDER_FULL, DYNAMIC_WS_EXPR)) {
            replace_once(&buf, &rd, cap, PLACEHOLDER, DYNAMIC_WS_FALLBACK);
        }
    }

    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_send(req, buf, rd);
    free(buf);
    return ESP_OK;
}

/* 流式发送大文件（支持 .gz 回退） */
static esp_err_t send_large_file(httpd_req_t *req, const char *path,
                                 const char *ctype)
{
    char gz_path[256];
    snprintf(gz_path, sizeof(gz_path), "%s.gz", path);

    struct stat st;
    const char *use = path;
    bool gzip = false;
    if (stat(path, &st) != 0) {
        if (stat(gz_path, &st) == 0) {
            use = gz_path;
            gzip = true;
        } else {
            httpd_resp_send_404(req);
            return ESP_OK;
        }
    }

    FILE *f = fopen(use, "rb");
    if (!f) {
        httpd_resp_send_404(req);
        return ESP_OK;
    }

    httpd_resp_set_type(req, ctype);
    if (gzip) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    char *buf = malloc(CHUNK_SIZE);
    if (!buf) {
        fclose(f);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    size_t rd;
    while ((rd = fread(buf, 1, CHUNK_SIZE, f)) > 0) {
        esp_err_t ret = httpd_resp_send_chunk(req, buf, rd);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "发送中断 (%s)，文件 %s", esp_err_to_name(ret), use);
            break;
        }
    }
    free(buf);
    fclose(f);
    httpd_resp_send_chunk(req, NULL, 0);
    ESP_LOGI(TAG, "已发送 %s%s", use, gzip ? " (gzip)" : "");
    return ESP_OK;
}

/* ---------------- URI handler ---------------- */
static esp_err_t file_handler(httpd_req_t *req)
{
    /* 路径：/1.8.8/<name> */
    const char *uri = req->uri;
    if (strncmp(uri, "/1.8.8/", 7) != 0) {
        httpd_resp_send_404(req);
        return ESP_OK;
    }
    const char *name = uri + 7;

    /* 剥离 query string（如 /1.8.8/?server=ws://... → /1.8.8/） */
    char namebuf[128];
    const char *q = strchr(name, '?');
    if (q != NULL) {
        size_t nlen = (size_t)(q - name);
        if (nlen >= sizeof(namebuf)) nlen = sizeof(namebuf) - 1;
        memcpy(namebuf, name, nlen);
        namebuf[nlen] = '\0';
        name = namebuf;
    }

    /* 防目录穿越 */
    if (strstr(name, "..") != NULL || strchr(name, '\\') != NULL) {
        httpd_resp_send_404(req);
        return ESP_OK;
    }

    char path[256];
    snprintf(path, sizeof(path), "%s/1.8.8/%s", WEB_ROOT, name);

    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        /* 目录 → index.html */
        snprintf(path, sizeof(path), "%s/1.8.8/%s/index.html", WEB_ROOT, name);
    }

    /* index.html 注入 IP */
    if (strcmp(name, "index.html") == 0 || strcmp(name, "") == 0) {
        char real[256];
        snprintf(real, sizeof(real), "%s/1.8.8/index.html", WEB_ROOT);
        return send_small_file(req, real, "text/html", true);
    }

    /* 类型映射 */
    const char *ctype = "application/octet-stream";
    const char *dot = strrchr(name, '.');
    if (dot) {
        if (strcmp(dot, ".html") == 0) ctype = "text/html";
        else if (strcmp(dot, ".js") == 0) ctype = "application/javascript";
        else if (strcmp(dot, ".css") == 0) ctype = "text/css";
        else if (strcmp(dot, ".png") == 0) ctype = "image/png";
        else if (strcmp(dot, ".epk") == 0) ctype = "application/octet-stream";
        else if (strcmp(dot, ".lang") == 0) ctype = "text/plain";
    }

    return send_large_file(req, path, ctype);
}

/* ---------------- 启动 ---------------- */
static esp_err_t root_redirect(httpd_req_t *req)
{
    /* 不再把局域网 IP 写进 server 参数：index.html 会按当前访问主机自动算 WS 地址。
     * 局域网、公网 IP、域名、反代/隧道地址都能连回同一个主机。 */
    char ip[32];
    get_ip_str(ip, sizeof(ip));
    ESP_LOGI(TAG, "本机局域网地址 http://%s/1.8.8/；跨网请用公网 IP/域名访问并转发 80+8081", ip);
    const char *loc = "/1.8.8/";
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

bool mc_http_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = HTTP_PORT;
    cfg.max_uri_handlers = 8;
    cfg.max_open_sockets = 8;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 8192;
    cfg.uri_match_fn = httpd_uri_match_wildcard;

    if (httpd_start(&s_httpd, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP 服务器启动失败（端口 %d）", HTTP_PORT);
        return false;
    }

    static const httpd_uri_t file_uri = {
        .uri       = "/1.8.8/*",
        .method    = HTTP_GET,
        .handler   = file_handler,
        .user_ctx  = NULL,
    };
    if (httpd_register_uri_handler(s_httpd, &file_uri) != ESP_OK) {
        ESP_LOGE(TAG, "注册文件 URI 失败");
        httpd_stop(s_httpd);
        s_httpd = NULL;
        return false;
    }

    static const httpd_uri_t root_uri = {
        .uri       = "/",
        .method    = HTTP_GET,
        .handler   = root_redirect,
        .user_ctx  = NULL,
    };
    if (httpd_register_uri_handler(s_httpd, &root_uri) != ESP_OK) {
        ESP_LOGE(TAG, "注册根 URI 失败");
        httpd_stop(s_httpd);
        s_httpd = NULL;
        return false;
    }

    ESP_LOGI(TAG, "HTTP 服务器已启动：http://0.0.0.0:%d/1.8.8/", HTTP_PORT);
    return true;
}
