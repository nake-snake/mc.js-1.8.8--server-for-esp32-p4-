/*
 * mc_ws.h - WebSocket 服务器（基于 esp_http_server 升级）
 *   每个 MC/Eagler 数据包 = 一个 WebSocket 二进制帧。
 *   帧分发：CS_EAGLER → mc_eagler_on_binary；CS_MC_* → mc_proto_on_packet。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MC_WS_MAX_CLIENTS   100     /* 人数上限：100 人同时在线 */

/* 客户端连接状态（握手 → MC） */
typedef enum {
    CS_EAGLER = 0,      /* Eagler 握手阶段 */
    CS_MC_LOGIN,        /* MC LOGIN（发 Login Success） */
    CS_MC_PLAY,         /* 游戏中 */
    CS_CLOSED,
} mc_state_t;

/* 客户端（每 WebSocket 连接） */
typedef struct mc_client mc_client_t;

struct mc_client {
    int fd;                     /* httpd sockfd */
    bool active;

    mc_state_t state;

    /* Eagler 握手信息 */
    uint8_t  eagler_proto;      /* 协商的 Eagler 协议版本 (2/3/4) */
    uint16_t mc_ver;            /* 47 */
    char username[17];
    uint64_t uuid_msb, uuid_lsb;

    /* MC 状态 */
    int entity_id;
    double pos_x, pos_y, pos_z;
    float  yaw, pitch;
    bool   on_ground;
    int    keepalive_id;        /* 最近发出的 keepalive id */
    uint32_t last_ka_ms;        /* 上次发 keepalive 时间 */
    uint32_t last_rx_ms;        /* 最近收到包时间 */
    uint32_t no_rx_since_ms;    /* 连续无响应起点（0=正常）；用于二次确认避免误踢 */

    /* 背包（index 0-35：0-8 热键栏, 9-35 主背包；id=0 空） */
    int16_t inv_id[36];
    uint8_t inv_cnt[36];
    uint16_t inv_dmg[36];       /* 物品耐久损耗（工具：damage 值，越大越旧） */
    int8_t current_item;        /* 热键栏选中 0-8 */

    /* ---- 生命 / 伤害 / 饥饿 ---- */
    float  health;              /* 0-20 */
    float  hunger;              /* 0-20 */
    float  saturation;          /* 0-5 */
    float  exhaustion;          /* 饱食度消耗累积 */
    int    air;                 /* 水中氧气 0-300 */
    uint32_t last_damage_ms;    /* 上次受伤时间（无敌帧） */
    uint32_t join_grace_ms;     /* 进服保护截止时刻：期间不计摔落伤害 */
    double fall_start_y;        /* 开始下落时的 Y（摔落伤害） */
    bool   fall_tracking;       /* 是否正在追踪下落 */
    bool   in_water;            /* 上一 tick 是否在水里（溺水判定） */

    /* ---- 挖掘状态（服务端验证硬度与工具） ---- */
    int32_t dig_x, dig_y, dig_z;
    uint32_t dig_start_ms;
    uint8_t dig_face;

    /* 随身 2×2 合成（窗口 slot 1-4 = 网格，slot 0 = 输出） */
    int16_t cg_id[4];
    uint8_t cg_cnt[4];
    int16_t out_id;
    int8_t out_cnt;

    /* 服务器侧光标物品（与客户端光标同步） */
    int16_t cursor_id;
    uint8_t cursor_cnt;

    /* MC1.8 拖拽分发状态：btn=0 开始 / btn=1 经过槽位(仅记录) / btn=2 结束(统一分配) */
    bool    dragging;
    uint8_t drag_mode;              /* 5=左键均分 6=右键每格1个 */
    uint8_t drag_win;               /* 拖拽所在窗口 id */
    uint8_t drag_count;
    int16_t drag_slots[64];         /* 经过的槽位（去重） */

    /* 工作台窗口（windowId=1，3×3） */
    int16_t wb_id[9];
    uint8_t wb_cnt[9];
    int16_t wb_out_id;
    int8_t  wb_out_cnt;
    bool    wb_open;              /* 工作台窗口当前是否打开（决定 give_item 回包窗口） */

    /* 箱子窗口（windowId=2，27 格） */
    bool    chest_open;
    int     chest_x, chest_y, chest_z;   /* 当前打开的箱子坐标 */

    /* 动态区块加载：以 stream_cx/cz 为中心的 9x9 已加载位图。
     * 玩家跨出中心区块时整体平移，边缘新区块排队补发。 */
    int      stream_cx, stream_cz;      /* 位图对应的区块中心 */
    int      scan_dz, scan_dx;          /* 增量扫描游标（-R..R） */
    uint32_t last_stream_ms;            /* 上次加载时间（限速） */
    uint8_t  chunk_map[81];             /* 相对中心 (2R+1)^2 的区块是否已发 */

    /* 发送缓冲（每连接堆分配，用于大包如 chunk） */
    uint8_t *tx_buf;
    uint32_t tx_cap;
};

/* 客户端表（ws 层持有） */
extern mc_client_t mc_ws_clients[MC_WS_MAX_CLIENTS];

/* 启动 WebSocket 服务器（端口 8081），成功返回 true */
bool mc_ws_server_start(void);

/* 发送二进制帧（完整包负载）；失败时标记连接失效 */
void mc_ws_send_binary(mc_client_t *c, const uint8_t *data, size_t len);

/* 发送文本帧 */
void mc_ws_send_text(mc_client_t *c, const char *text);

/* 关闭连接并清理 */
void mc_ws_close_client(mc_client_t *c);

/* 帧分发入口（ws 层内部调用，由各协议模块实现） */
void mc_eagler_on_binary(mc_client_t *c, const uint8_t *data, size_t len);
void mc_proto_on_packet(mc_client_t *c, const uint8_t *data, size_t len);
void mc_proto_client_closed(mc_client_t *c);

#ifdef __cplusplus
}
#endif
