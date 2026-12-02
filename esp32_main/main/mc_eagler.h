/*
 * mc_eagler.h - EaglercraftX 1.8 握手协议（WebSocket 二进制帧）
 *   流程：客户端版本包 → 0x02 响应 → 0x04 登录请求 → 0x05 允许 →
 *         0x07 profile(可选) → 0x08 完成 → 0x09 完成 → MC 协议
 */
#pragma once

#include "mc_ws.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 处理一个 Eagler 握手二进制帧 */
void mc_eagler_on_binary(mc_client_t *c, const uint8_t *data, size_t len);

/* 断开清理（握手未完成时） */
void mc_eagler_client_closed(mc_client_t *c);

#ifdef __cplusplus
}
#endif
