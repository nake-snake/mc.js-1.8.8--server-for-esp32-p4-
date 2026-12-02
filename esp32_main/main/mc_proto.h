/*
 * mc_proto.h - Minecraft 1.8.8 (协议47) 服务器协议
 *   每个 MC 数据包封装为一个 WebSocket 二进制帧（无长度前缀、无压缩）。
 *   Eagler 握手完成后进入 MC 协议。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "mc_ws.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 启动 MC 服务器逻辑（由游戏任务调用） */
void mc_proto_init(void);

/* 新客户端：Eagler 握手完成，进入 MC 登录 */
void mc_proto_enter_login(mc_client_t *c);

/* 游戏主循环 tick（keepalive 等），now_ms 为单调时钟 */
void mc_proto_tick(uint32_t now_ms);

/* 断开清理 */
void mc_proto_client_closed(mc_client_t *c);

/* 广播聊天消息（文本，自动包 JSON） */
void mc_broadcast_chat(const char *text);

/* 向所有玩家广播方块变化（玩家改动后调用） */
void mc_broadcast_block_change(int x, int y, int z);

/* 重置所有玩家背包存档（串口 r 命令） */
void mc_proto_reset_inventories(void);

#ifdef __cplusplus
}
#endif
