/*
 * mc_http.h - 客户端静态文件托管（HTTP 80）
 *   从 SD 卡 /sdcard/mcjs_client/ 流式提供 EaglercraftX 客户端文件。
 *   index.html 中旧的 __SERVER_ADDR__ 会被替换为“按当前访问主机计算 WS 地址”的 JS 表达式，
 *   兼容局域网 IP、公网 IP、域名和 https 反代/隧道。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool mc_http_server_start(void);

#ifdef __cplusplus
}
#endif
