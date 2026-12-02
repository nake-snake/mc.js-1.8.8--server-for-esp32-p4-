/*
 * mc_proto.c - Minecraft 1.8.8 (协议47) 服务器协议核心
 *
 * 登录流程：Login Success → Join Game → Spawn Position → Time → Player
 * Abilities → 出生区域区块 → Player Position And Look。
 * 收包：KeepAlive / Chat / Player 移动 / Digging / Block Place 等。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dirent.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "mbedtls/md5.h"

#include "mc_proto.h"
#include "mc_ws.h"
#include "mc_world188.h"
#include "mc_save.h"

static const char *TAG = "mc_proto";

/* 前置声明（表驱动函数定义在发包函数之前，需要引用） */
static void send_set_slot(mc_client_t *c, int slot, int16_t item_id, int8_t count, int16_t damage);
static void send_chat(mc_client_t *c, const char *json);
static void save_chests(void);
static void save_inventory(mc_client_t *c);
static void load_inventory(mc_client_t *c);

/* ---------------- 常量 ---------------- */
#define PROTO_VER       47
#define GAMEMODE        0               /* 生存 */
#define DIMENSION       0               /* 主世界 */
#define DIFFICULTY      0               /* 和平 */
#define MAX_PLAYERS     8
#define LEVEL_TYPE      "flat"

#define KA_INTERVAL_MS  1500
/* 超时放宽到 120s：EaglercraftX 浏览器客户端在静止时未必稳定的每 1.5s 回
 * Keep Alive，30s 太激进，会把还在正常游玩的玩家踢下线。真正的断线由
 * WebSocket/TCP 层关闭事件处理，这里只兜底清理"僵尸槽"。 */
#define KA_TIMEOUT_MS   120000
/* 无响应二次确认宽限：首次超时后等待这段时间仍无任何包才真正断开，
 * 避免客户端重连瞬间旧槽残留被误判后广播假"退出游戏"。 */
#define KA_TIMEOUT_GRACE_MS  30000

/* 进服发 9x9=81 区块作完整视野（已验证稳定配置）。
 * 世界保持 section0+section1（y0..31）2 段结构；EaglercraftX 客户端
 * 对多 section 增量合并存在缺陷，6 段会导致地形错位与资源耗尽退出。 */
#define SPAWN_RADIUS    4

/* 动态区块加载已停用：客户端在无卸载机制时会持续累积区块直至内存耗尽
 * （表现为“玩一会资源终止退出”）。改回固定 9x9 一次性加载。 */
#define STREAM_RADIUS   4
#define STREAM_PER_TICK 1

/* ---------------- 昼夜 / 游戏刻 ---------------- */
#define TICKS_PER_DAY   24000
#define TICK_MS         50              /* 与 game_task 的 GAME_TICK_MS 一致 */
#define DAY_LEN_MS      (TICKS_PER_DAY * (uint32_t)TICK_MS)   /* 一整天 20 分钟 */

/* ---------------- 生命 / 饥饿 ---------------- */
#define MAX_HEALTH      20.0f
#define MAX_HUNGER      20.0f
#define MAX_AIR         300
#define HUNGER_TICK_MS  4000            /* 每 4s 消耗一点饱食度（活跃时） */
#define HEAL_TICK_MS    1000            /* 饱食度高时每秒回 1 心 */
#define STARVE_TICK_MS  4000            /* 饥饿见底时每 4s 扣 1 心 */
#define DROWN_TICK_MS   1000            /* 溺水时每秒扣 2 心 */
#define INVULN_MS       500             /* 受伤无敌帧 */

/* ---------------- 方块硬度 / 工具 ---------------- */
/* 工具类型 */
#define TOOL_NONE 0
#define TOOL_PICK 1     /* 镐：石头/矿石 */
#define TOOL_AXE  2     /* 斧：木头 */
#define TOOL_SHOVEL 3   /* 铲：泥土/沙子/砂砾 */
#define TOOL_SWORD 4    /* 剑 */

/* 材质等级 0=徒手 1=木 2=石 3=铁 4=钻石 */
typedef struct { uint8_t type; uint8_t tier; uint16_t max_dmg; } tool_info_t;

/* ---------------- 掉落物实体 ---------------- */
#define MAX_ITEM_ENTS   32
#define ITEM_EID_BASE   10000
#define ITEM_LIFETIME_MS 20000

typedef struct {
    bool     active;
    int32_t  entity_id;
    double   x, y, z;
    double   vx, vy, vz;        /* 速度（格/秒） */
    uint16_t block_id;
    uint8_t  count;
    uint32_t born_ms;
    uint32_t last_phys_ms;      /* 上次物理步进时间 */
    bool     on_ground;
} item_ent_t;

static item_ent_t s_items[MAX_ITEM_ENTS];
static int32_t s_next_item_eid = ITEM_EID_BASE;

/* ---------------- 生物实体 ---------------- */
#define MAX_MOBS         32
#define MOB_EID_BASE     20000
#define MOB_LIFETIME_MS  180000          /* 3 分钟无玩家附近则清理 */
#define MOB_ATTACK_RANGE 2.2
#define MOB_AI_INTERVAL  600             /* AI 决策间隔 ms */

/* 实体类型 ID（MC 1.8 / EaglercraftX） */
#define ET_CREEPER   50
#define ET_SKELETON  51
#define ET_ZOMBIE    54
#define ET_PIG       90
#define ET_SHEEP     91
#define ET_COW       92
#define ET_CHICKEN   93

typedef struct {
    bool     active;
    int32_t  entity_id;
    int      type;              /* 实体类型 ID */
    bool     hostile;
    double   x, y, z;
    double   vx, vy, vz;
    float    yaw, pitch, head_yaw;
    float    health, max_health;
    int      target_idx;        /* 追击的玩家索引，-1 无 */
    uint32_t last_attack_ms;
    uint32_t last_ai_ms;
    uint32_t born_ms;
    bool     on_ground;
} mob_t;

static mob_t s_mobs[MAX_MOBS];
static int32_t s_next_mob_eid = MOB_EID_BASE;

/* ---------------- 箱子容器存储 ---------------- */
#define MAX_CHESTS  16
typedef struct {
    bool     used;
    int      x, y, z;
    int16_t  id[27];
    uint8_t  cnt[27];
    uint16_t dmg[27];
} chest_t;
static chest_t s_chests[MAX_CHESTS];

/* ---------------- 树苗生长跟踪 ---------------- */
#define MAX_SAPLINGS 64
typedef struct {
    bool used;
    int x, y, z;
    uint32_t plant_ms;      /* 放置时刻 */
} sapling_t;
static sapling_t s_saplings[MAX_SAPLINGS];

/* 生物静态属性表 */
typedef struct { int type; bool hostile; float hp; } mob_def_t;
static const mob_def_t s_mob_defs[] = {
    { ET_PIG,      false, 10.0f },
    { ET_SHEEP,    false, 8.0f  },
    { ET_COW,      false, 10.0f },
    { ET_CHICKEN,  false, 4.0f  },
    { ET_ZOMBIE,   true,  20.0f },
    { ET_SKELETON, true,  16.0f },
    { ET_CREEPER,  true,  20.0f },
};

/* ---------------- VarInt / buf ---------------- */
typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} pbuf;

static void pb_init(pbuf *b, uint8_t *d, size_t cap) { b->data = d; b->len = 0; b->cap = cap; }

static bool pb_u8(pbuf *b, uint8_t v)
{
    if (b->len + 1 > b->cap) return false;
    b->data[b->len++] = v;
    return true;
}
static bool pb_i8(pbuf *b, int8_t v) { return pb_u8(b, (uint8_t)v); }
static bool pb_bool(pbuf *b, bool v) { return pb_u8(b, v ? 1 : 0); }
static bool pb_i16(pbuf *b, int16_t v)
{
    if (b->len + 2 > b->cap) return false;
    b->data[b->len++] = (uint8_t)((v >> 8) & 0xFF);
    b->data[b->len++] = (uint8_t)(v & 0xFF);
    return true;
}
static bool pb_u16(pbuf *b, uint16_t v) { return pb_i16(b, (int16_t)v); }
static bool pb_i32(pbuf *b, int32_t v)
{
    if (b->len + 4 > b->cap) return false;
    b->data[b->len++] = (uint8_t)((v >> 24) & 0xFF);
    b->data[b->len++] = (uint8_t)((v >> 16) & 0xFF);
    b->data[b->len++] = (uint8_t)((v >> 8) & 0xFF);
    b->data[b->len++] = (uint8_t)(v & 0xFF);
    return true;
}
static bool pb_i64(pbuf *b, int64_t v)
{
    if (b->len + 8 > b->cap) return false;
    for (int i = 7; i >= 0; i--) {
        b->data[b->len++] = (uint8_t)((v >> (i * 8)) & 0xFF);
    }
    return true;
}
static bool pb_f32(pbuf *b, float v)
{
    union { float f; uint32_t u; } u; u.f = v;
    return pb_i32(b, (int32_t)u.u);
}
static bool pb_f64(pbuf *b, double v)
{
    union { double d; uint64_t u; } u; u.d = v;
    return pb_i64(b, (int64_t)u.u);
}
static bool pb_varint(pbuf *b, int32_t v)
{
    uint32_t u = (uint32_t)v;
    do {
        uint8_t t = (uint8_t)(u & 0x7F);
        u >>= 7;
        if (u) t |= 0x80;
        if (!pb_u8(b, t)) return false;
    } while (u);
    return true;
}
static bool pb_string(pbuf *b, const char *s)
{
    size_t n = strlen(s);
    if (!pb_varint(b, (int32_t)n)) return false;
    if (b->len + n > b->cap) return false;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    return true;
}
static bool pb_position(pbuf *b, int x, int y, int z)
{
    /* EaglercraftX PackedPosition：x<<38 | y<<26 | z（与 dig 0x07 客户端解包一致） */
    uint64_t v = (((uint64_t)(x & 0x3FFFFFF)) << 38)
               | (((uint64_t)(y & 0xFFF)) << 26)
               | ((uint64_t)(z & 0x3FFFFFF));
    return pb_i64(b, (int64_t)v);
}

/* reader */
static const uint8_t *r_ptr;
static size_t r_len, r_off;

static void rd_init(const uint8_t *d, size_t n) { r_ptr = d; r_len = n; r_off = 0; }
static bool rd_u8(uint8_t *v)
{
    if (r_off + 1 > r_len) return false;
    *v = r_ptr[r_off++];
    return true;
}
static bool rd_i8(int8_t *v) { uint8_t t; if (!rd_u8(&t)) return false; *v = (int8_t)t; return true; }
static bool rd_i32(int32_t *v)
{
    if (r_off + 4 > r_len) return false;
    *v = ((int32_t)r_ptr[r_off] << 24) | ((int32_t)r_ptr[r_off + 1] << 16)
       | ((int32_t)r_ptr[r_off + 2] << 8) | (int32_t)r_ptr[r_off + 3];
    r_off += 4;
    return true;
}
static bool rd_i64(int64_t *v)
{
    if (r_off + 8 > r_len) return false;
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u = (u << 8) | r_ptr[r_off + i];
    r_off += 8;
    *v = (int64_t)u;
    return true;
}
static bool rd_bool(bool *v) { uint8_t t; if (!rd_u8(&t)) return false; *v = t != 0; return true; }
static bool rd_varint(int32_t *v)
{
    uint32_t u = 0;
    int shift = 0;
    for (int i = 0; i < 5; i++) {
        if (r_off + 1 > r_len) return false;
        uint8_t t = r_ptr[r_off++];
        u |= (uint32_t)(t & 0x7F) << shift;
        if (!(t & 0x80)) { *v = (int32_t)u; return true; }
        shift += 7;
    }
    return false;
}
static bool rd_string(char *out, size_t cap)
{
    int32_t n;
    if (!rd_varint(&n) || n < 0 || (size_t)n + 1 > cap) return false;
    if (r_off + (size_t)n > r_len) return false;
    memcpy(out, r_ptr + r_off, (size_t)n);
    r_off += (size_t)n;
    out[n] = '\0';
    return true;
}
static bool __attribute__((unused)) rd_position (int *x, int *y, int *z)
{
    int64_t v;
    if (!rd_i64(&v)) return false;
    int32_t ux = (int32_t)((v >> 38) & 0x3FFFFFF);
    int32_t uz = (int32_t)((v >> 12) & 0x3FFFFFF);
    if (ux >= (1 << 25)) ux -= (1 << 26);
    if (uz >= (1 << 25)) uz -= (1 << 26);
    *x = ux; *y = (int)(v & 0xFFF); *z = uz;
    return true;
}
static void __attribute__((unused)) rd_skip (size_t n) { r_off += n; }
static bool rd_f64_p(double *v)
{
    if (r_off + 8 > r_len) return false;
    uint64_t u = 0;
    for (int i = 0; i < 8; i++) u = (u << 8) | r_ptr[r_off + i];
    r_off += 8;
    union { double d; uint64_t u; } cv; cv.u = u;
    *v = cv.d;
    return true;
}
static bool rd_f32_p(float *v)
{
    if (r_off + 4 > r_len) return false;
    uint32_t u = ((uint32_t)r_ptr[r_off] << 24) | ((uint32_t)r_ptr[r_off + 1] << 16)
               | ((uint32_t)r_ptr[r_off + 2] << 8) | (uint32_t)r_ptr[r_off + 3];
    r_off += 4;
    union { float f; uint32_t u; } cv; cv.u = u;
    *v = cv.f;
    return true;
}
static bool rd_i16p(int16_t *v)
{
    if (r_off + 2 > r_len) return false;
    *v = (int16_t)(((int16_t)r_ptr[r_off] << 8) | r_ptr[r_off + 1]);
    r_off += 2;
    return true;
}

/* ---------------- 方块硬度 / 工具 / 掉落 表 ---------------- */
/* 方块硬度（越大挖得越久；-1 表示不可挖，如基岩） */
static float block_hardness(uint16_t id)
{
    switch (id) {
    case 7:  return -1.0f;   /* 基岩 */
    case 1:  return 1.5f;    /* 石头 */
    case 4:  return 2.0f;    /* 圆石 */
    case 2:  return 0.6f;    /* 草方块 */
    case 3:  return 0.5f;    /* 泥土 */
    case 12: return 0.5f;    /* 沙子 */
    case 13: return 0.6f;    /* 砂砾 */
    case 17: return 2.0f;    /* 原木 */
    case 18: return 0.2f;    /* 树叶 */
    case 5:  return 2.0f;    /* 木板 */
    case 58: return 2.5f;    /* 工作台 */
    case 54: return 2.5f;    /* 箱子 */
    case 61: return 3.5f;    /* 熔炉 */
    case 50: return 0.0f;    /* 火把 */
    case 20: return 0.3f;    /* 玻璃 */
    case 35: return 0.8f;    /* 羊毛 */
    case 9:  case 8: return -1.0f; /* 水 */
    default: return 1.0f;
    }
}

/* 手持物品 id → 可放置方块 id；0 表示不可放置
 * 注意：床(355)、木门(324) 的物品 id 大于 196，不能再用 held>196 一律拦截 */
static uint16_t item_to_block(uint16_t item)
{
    switch (item) {
    case 324: return 64;      /* 木门 item → door block */
    case 355: return 26;      /* 床 item → bed block */
    case 350:                 /* 小麦等工具/材料不可放置 */
    case 270: case 271: case 268: case 269:
    case 274: case 275: case 272: case 273:
    case 293: case 294: case 276: case 285:
        return 0;
    default:
        return item <= 196 ? item : 0;
    }
}

/* 手持物品 id → 工具信息（类型、材质等级、最大耐久损耗） */
static tool_info_t tool_info(int16_t id)
{
    tool_info_t t = { TOOL_NONE, 0, 0 };
    switch (id) {
    /* 镐 */
    case 270: t = (tool_info_t){ TOOL_PICK, 1, 59 }; break;   /* 木镐 */
    case 274: t = (tool_info_t){ TOOL_PICK, 2, 131 }; break;  /* 石镐 */
    case 293: t = (tool_info_t){ TOOL_PICK, 3, 250 }; break;  /* 铁镐 */
    case 278: t = (tool_info_t){ TOOL_PICK, 4, 1561 }; break; /* 钻石镐 */
    /* 斧 */
    case 271: t = (tool_info_t){ TOOL_AXE, 1, 59 }; break;
    case 275: t = (tool_info_t){ TOOL_AXE, 2, 131 }; break;
    case 294: t = (tool_info_t){ TOOL_AXE, 3, 250 }; break;
    case 279: t = (tool_info_t){ TOOL_AXE, 4, 1561 }; break;
    /* 铲 */
    case 269: t = (tool_info_t){ TOOL_SHOVEL, 1, 59 }; break;
    case 273: t = (tool_info_t){ TOOL_SHOVEL, 2, 131 }; break;
    case 285: t = (tool_info_t){ TOOL_SHOVEL, 3, 250 }; break;
    case 277: t = (tool_info_t){ TOOL_SHOVEL, 4, 1561 }; break;
    /* 剑 */
    case 268: t = (tool_info_t){ TOOL_SWORD, 1, 59 }; break;
    case 272: t = (tool_info_t){ TOOL_SWORD, 2, 131 }; break;
    case 276: t = (tool_info_t){ TOOL_SWORD, 3, 250 }; break;
    case 283: t = (tool_info_t){ TOOL_SWORD, 4, 1561 }; break;
    default: break;
    }
    return t;
}

/* 本服可能合法存在的 item id 白名单。
 * 关键：床/门是 block 26/64，但没有同号 item；旧版本曾掉落 item 26，
 * 客户端会创建 ItemStack(C=null)，下一 tick 在 EntityPlayer.onLivingUpdate
 * 调 item.onUpdate() 时崩溃（null.edv）。所有进入背包/掉落/SetSlot 的 id
 * 都必须先过这一关，存档里的坏 id 也要在加载时清掉。 */
static bool valid_item_id(int16_t id)
{
    switch (id) {
    /* 方块对应 item（只列本服会产出/给予的） */
    case 3: case 4: case 5: case 6: case 12: case 13:
    case 14: case 15: case 16: case 17: case 18: case 20: case 22:
    case 35: case 50: case 54: case 56: case 58: case 61: case 73:
    case 133:
    /* 材料 / 食物 / 战利品 */
    case 263: case 264: case 266: case 280:
    case 288: case 289: case 319: case 350: case 352:
    case 367: case 519:
    /* 特殊物品 */
    case 324: case 355:
    /* 工具 */
    case 268: case 269: case 270: case 271: case 272: case 273:
    case 274: case 275: case 276: case 277: case 278: case 279:
    case 283: case 285: case 293: case 294:
        return true;
    default:
        return false;
    }
}

/* 判断某方块用当前工具能否掉落；返回掉落物 item id（0=不掉落） */
static int16_t block_drop_id(uint16_t id, tool_info_t tool)
{
    switch (id) {
    case 1:  /* 石头：需镐，掉圆石 */
        if (tool.type == TOOL_PICK) return 4;
        return 0;
    case 4:  /* 圆石：需镐 */
        if (tool.type == TOOL_PICK) return 4;
        return 0;
    case 15: /* 铁矿石：需石镐以上，掉铁锭（跳过熔炼） */
        if (tool.type == TOOL_PICK && tool.tier >= 2) return 266;
        return 0;
    case 16: /* 煤矿石：需镐，掉煤 */
        if (tool.type == TOOL_PICK) return 263;
        return 0;
    case 56: /* 钻石矿：需铁镐以上，掉钻石 */
        if (tool.type == TOOL_PICK && tool.tier >= 3) return 264;
        return 0;
    case 2:  /* 草方块：铲掉泥土，徒手也掉泥土 */
        return 3;
    case 3:  case 12: case 13: /* 泥土/沙子/砂砾：徒手可掉 */
        return (int16_t)id;
    case 17: /* 原木：斧最佳，徒手也可掉 */
        return 17;
    case 18: /* 树叶：徒手掉（偶尔树苗，简化为树苗） */
        return 6;
    case 5:  case 58: case 54: case 61: case 35:
        return (int16_t)id;
    case 64: /* 木门掉落门物品 324（不是方块 id 64） */
        return 324;
    case 26: /* 床已在挖掘处单独掉落 item 355，避免重复生成方块 26 */
        return 0;
    case 20: /* 玻璃：徒手不掉落 */
        return 0;
    default:
        /* 只有确实存在同号 item 的方块才能掉自身；床/门等无 item 的方块返回 0 */
        return valid_item_id((int16_t)id) ? (int16_t)id : 0;
    }
}

/* 手上工具损耗 1 点，耐久耗尽则工具消失 */
static void damage_held_tool(mc_client_t *c)
{
    int h = c->current_item;
    if (h < 0 || h > 8) return;
    int16_t id = c->inv_id[h];
    tool_info_t t = tool_info(id);
    if (t.type == TOOL_NONE) return;
    if (c->inv_dmg[h] >= t.max_dmg) return;
    c->inv_dmg[h]++;
    if (c->inv_dmg[h] >= t.max_dmg) {
        /* 工具损坏 */
        c->inv_id[h] = 0; c->inv_cnt[h] = 0; c->inv_dmg[h] = 0;
        send_set_slot(c, 36 + h, -1, 0, 0);
        send_chat(c, "{\"text\":\"你的工具损坏了！\",\"color\":\"red\"}");
    } else {
        send_set_slot(c, 36 + h, id, (int8_t)c->inv_cnt[h], c->inv_dmg[h]);
    }
}

/* ---------------- 工具 ---------------- */
static int s_next_entity = 1;

static void json_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 1 < cap; p++) {
        char ch = *p;
        if (ch == '"' || ch == '\\') {
            if (o + 2 < cap) { out[o++] = '\\'; out[o++] = ch; }
        } else if (ch == '\n') {
            if (o + 2 < cap) { out[o++] = '\\'; out[o++] = 'n'; }
        } else if (ch < 0x20) {
            if (o + 6 < cap) { o += (size_t)sprintf(out + o, "\\u%04x", ch); }
        } else {
            out[o++] = ch;
        }
    }
    out[o] = '\0';
}

/* ---------------- 发包 ---------------- */
static void send_packet(mc_client_t *c, const pbuf *b)
{
    if (!c->active) return;
    mc_ws_send_binary(c, b->data, b->len);
}

/* Login Success (LOGIN 状态 0x02) */
static void send_login_success(mc_client_t *c)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x02);
    char uuid_str[40];
    uint64_t msb = c->uuid_msb, lsb = c->uuid_lsb;
    snprintf(uuid_str, sizeof(uuid_str),
             "%08x-%04x-%04x-%04x-%012llx",
             (unsigned)(msb >> 32), (unsigned)((msb >> 16) & 0xFFFF),
             (unsigned)(msb & 0xFFFF), (unsigned)((lsb >> 48) & 0xFFFF),
             (unsigned long long)(lsb & 0xFFFFFFFFFFFFLL));
    pb_string(&b, uuid_str);
    pb_string(&b, c->username);
    send_packet(c, &b);
}

/* Join Game (PLAY 0x01) */
static void send_join_game(mc_client_t *c)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x01);
    pb_i32(&b, c->entity_id);           /* 1.8 Join Game: entityId 是 Int(4B) */
    pb_u8(&b, GAMEMODE);
    pb_i8(&b, DIMENSION);
    pb_u8(&b, DIFFICULTY);
    pb_u8(&b, MAX_PLAYERS);
    pb_string(&b, LEVEL_TYPE);
    pb_bool(&b, false);                 /* reduced debug */
    send_packet(c, &b);
}

/* Spawn Position (0x05) */
static void send_spawn_position(mc_client_t *c)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x05);
    pb_position(&b, mc_world_spawn_x(), mc_world_spawn_y(), mc_world_spawn_z());
    send_packet(c, &b);
}

/* ---------------- 全局游戏时间 ---------------- */
static int64_t s_world_tick = 11000;    /* 从下午开始：约 1.5 分钟入夜，敌对生物能较快刷出 */
static uint32_t s_last_time_broadcast_ms = 0;
static uint32_t s_last_spawn_ms = 0;    /* 上次刷怪尝试时间（/night 后可立即重置） */
static uint32_t s_wake_ms[MC_WS_MAX_CLIENTS] = {0};   /* 睡床跳夜时刻（第一阶段） */
static uint32_t s_wake2_ms[MC_WS_MAX_CLIENTS] = {0};  /* 睡床起身时刻（第二阶段） */
static bool     s_sleeping[MC_WS_MAX_CLIENTS] = {false};
static int      s_sleep_bed_x[MC_WS_MAX_CLIENTS] = {0};
static int      s_sleep_bed_y[MC_WS_MAX_CLIENTS] = {0};
static int      s_sleep_bed_z[MC_WS_MAX_CLIENTS] = {0};

/* 当前是否为白天（0..12000 白天，12000..24000 夜晚） */
static bool world_is_day(void)
{
    int64_t t = s_world_tick % TICKS_PER_DAY;
    return t >= 0 && t < 13000;
}

/* 当前光照等级 0-15（白天 15，夜晚 7；生物刷怪用） */
static int __attribute__((unused)) world_light_level (void)
{
    return world_is_day() ? 15 : 7;
}

/* Time Update (0x03) */
static void send_time(mc_client_t *c)
{
    uint8_t sbuf[24];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x03);
    pb_i64(&b, s_world_tick);           /* world age */
    pb_i64(&b, s_world_tick);           /* time of day */
    send_packet(c, &b);
}

/* 向所有在线玩家广播时间 */
static void broadcast_time(void)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_time(c);
    }
}

/* 推进世界时间：按实际经过时间换算 tick */
static void advance_world_time(uint32_t now_ms, uint32_t dt_ms)
{
    s_world_tick += (int64_t)dt_ms * TICKS_PER_DAY / DAY_LEN_MS;
    if (s_world_tick > TICKS_PER_DAY) s_world_tick -= TICKS_PER_DAY;
    /* 天空光照：正午(6000)=15，午夜(18000)=0，正弦平滑 */
    double phase = 2.0 * 3.14159265 * ((double)s_world_tick / TICKS_PER_DAY - 0.25);
    int sky = (int)(7.5 + 7.5 * cos(phase));
    if (sky < 0) sky = 0;
    if (sky > 15) sky = 15;
    mc_world_set_sky_light((uint8_t)sky);
    /* 每 1 秒广播一次时间，客户端平滑过渡昼夜 */
    if (now_ms - s_last_time_broadcast_ms >= 1000) {
        s_last_time_broadcast_ms = now_ms;
        broadcast_time();
    }
}

/* Player Abilities (0x39) */
static void send_player_abilities(mc_client_t *c)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x39);
    pb_u8(&b, 0);                       /* flags: 生存，不能飞 */
    pb_f32(&b, 0.05f);                  /* fly speed */
    pb_f32(&b, 0.1f);                   /* walk speed */
    send_packet(c, &b);
}

/* Update Health (0x06)：health(float) + food(VarInt) + saturation(float) */
static void send_update_health(mc_client_t *c)
{
    uint8_t sbuf[24];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x06);
    pb_f32(&b, c->health);
    pb_varint(&b, (int32_t)c->hunger);
    pb_f32(&b, c->saturation);
    send_packet(c, &b);
}

/* Player Position And Look (0x08) */
static void send_pos_look(mc_client_t *c)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x08);
    pb_f64(&b, c->pos_x);
    pb_f64(&b, c->pos_y);
    pb_f64(&b, c->pos_z);
    pb_f32(&b, c->yaw);
    pb_f32(&b, c->pitch);
    pb_u8(&b, 0);                       /* flags */
    send_packet(c, &b);
}

/* Animation (0x0B)：entityId(VarInt) + animationId(u8)
 * EaglercraftX 逆向 Ef6()：animationId=2 调用 emT(0,0,0)，即 wakeUpPlayer()，
 * 这是服务器强制客户端起床的唯一正确方式。仅发 PosLook 不会清除客户端的
 * sleeping 标志，表现为“躺下后起不来”。 */
static void send_animation(mc_client_t *c, uint8_t anim_id)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0B);
    pb_varint(&b, c->entity_id);
    pb_u8(&b, anim_id);
    send_packet(c, &b);
}

/* 强制玩家起床：先发 Animation(2) 清 sleeping，再 PosLook 放到床边 */
static void wake_from_bed(mc_client_t *c, int pidx)
{
    if (pidx < 0 || pidx >= MC_WS_MAX_CLIENTS) return;
    s_wake_ms[pidx] = 0;
    s_wake2_ms[pidx] = 0;
    send_animation(c, 2);
    if (s_sleeping[pidx]) {
        c->pos_x = (double)s_sleep_bed_x[pidx] + 0.5;
        c->pos_y = (double)s_sleep_bed_y[pidx] + 1.1;
        c->pos_z = (double)s_sleep_bed_z[pidx] + 0.5;
        s_sleeping[pidx] = false;
    }
    c->fall_tracking = false;
    send_pos_look(c);
}

/* Chunk Data (0x21) */
static void send_chunk(mc_client_t *c, int cx, int cz, uint16_t section_mask)
{
    bool ground_up;
    uint16_t bitmask;
    int dlen = mc_world_serialize_chunk(cx, cz, section_mask,
                                        c->tx_buf + 64, (int)c->tx_cap - 64,
                                        &ground_up, &bitmask);
    if (dlen < 0) {
        ESP_LOGE(TAG, "区块 (%d,%d) 序列化失败，跳过", cx, cz);
        return;
    }
    ESP_LOGI(TAG, "chunk (%d,%d) dlen=%d bitmask=0x%x", cx, cz, dlen, bitmask);

    pbuf b; pb_init(&b, c->tx_buf, c->tx_cap);
    pb_varint(&b, 0x21);
    pb_i32(&b, cx);
    pb_i32(&b, cz);
    pb_bool(&b, ground_up);
    /* EaglercraftX(协议47) Chunk Data: sectionMask 是 u16 (FJf→C_x 读 2 字节)，
     * dataLen 是 VarInt (EFZ→EgU)。切勿把 sectionMask 写成 VarInt：
     * 那样会把 dataLen 的低字节吃进 mask，客户端解析错位 → 地面全空。
     * 之前“闪退/掉下去/假断线”的真正根因是 bitmask 之后的 dataLen 编码，
     * 现已确认 u16 + VarInt 组合是客户端 Dt3() 的唯一正确读法。 */
    pb_u16(&b, bitmask);
    pb_varint(&b, dlen);
    /* data 已序列化在 tx_buf+64 处，拷到包头之后 */
    memmove(b.data + b.len, c->tx_buf + 64, (size_t)dlen);
    b.len += (size_t)dlen;
    send_packet(c, &b);
}

/* Keep Alive (0x00)：1.8 负载为 int32 */
static void send_keepalive(mc_client_t *c)
{
    uint8_t sbuf[8];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x00);
    pb_i32(&b, ++c->keepalive_id);
    send_packet(c, &b);
    c->last_ka_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
}

/* Chat Message (0x02) */
static void send_chat(mc_client_t *c, const char *json)
{
    uint8_t sbuf[512];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x02);
    if (!pb_string(&b, json)) {
        ESP_LOGW(TAG, "聊天消息过长，已丢弃");
        return;
    }
    send_packet(c, &b);
}

/* Block Change (0x23) */
static void send_block_change(mc_client_t *c, int x, int y, int z, uint16_t state)
{
    uint8_t sbuf[24];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x23);
    pb_position(&b, x, y, z);
    pb_varint(&b, state);
    send_packet(c, &b);
}

/* Disconnect (0x40) */
static void __attribute__((unused)) send_disconnect (mc_client_t *c, const char *json)
{
    uint8_t sbuf[512];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x40);
    pb_string(&b, json);
    send_packet(c, &b);
}

/* Spawn Player (0x0C) */
static void send_spawn_player(mc_client_t *to, mc_client_t *who)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0C);
    pb_varint(&b, who->entity_id);
    pb_i64(&b, (int64_t)who->uuid_msb);
    pb_i64(&b, (int64_t)who->uuid_lsb);
    pb_i32(&b, (int32_t)(who->pos_x * 32.0));
    pb_i32(&b, (int32_t)(who->pos_y * 32.0));
    pb_i32(&b, (int32_t)(who->pos_z * 32.0));
    pb_u8(&b, (uint8_t)(who->yaw * 256.0f / 360.0f));
    pb_u8(&b, (uint8_t)(who->pitch * 256.0f / 360.0f));
    pb_i16(&b, 0);                      /* current item */
    pb_u8(&b, 0x7F);                    /* metadata 结束 */
    send_packet(to, &b);
}

/* Entity Teleport (0x18) */
static void send_entity_teleport(mc_client_t *to, mc_client_t *who)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x18);
    pb_varint(&b, who->entity_id);
    pb_i32(&b, (int32_t)(who->pos_x * 32.0));
    pb_i32(&b, (int32_t)(who->pos_y * 32.0));
    pb_i32(&b, (int32_t)(who->pos_z * 32.0));
    pb_u8(&b, (uint8_t)(who->yaw * 256.0f / 360.0f));
    pb_u8(&b, (uint8_t)(who->pitch * 256.0f / 360.0f));
    pb_bool(&b, who->on_ground);
    send_packet(to, &b);
}

/* Entity Relative Move (0x15) */
static void __attribute__((unused)) send_entity_move (mc_client_t *to, mc_client_t *who, int dx8, int dy8, int dz8)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x15);
    pb_varint(&b, who->entity_id);
    pb_i8(&b, (int8_t)dx8);
    pb_i8(&b, (int8_t)dy8);
    pb_i8(&b, (int8_t)dz8);
    pb_bool(&b, who->on_ground);
    send_packet(to, &b);
}

/* Entity Look (0x16) */
static void __attribute__((unused)) send_entity_look (mc_client_t *to, mc_client_t *who)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x16);
    pb_varint(&b, who->entity_id);
    pb_u8(&b, (uint8_t)(who->yaw * 256.0f / 360.0f));
    pb_u8(&b, (uint8_t)(who->pitch * 256.0f / 360.0f));
    pb_bool(&b, who->on_ground);
    send_packet(to, &b);
}

/* Spawn Object (0x0E) type=2 Item */
static void send_spawn_item(mc_client_t *to, const item_ent_t *it)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0E);
    pb_varint(&b, it->entity_id);
    pb_u8(&b, 2);                       /* type = Item */
    pb_i32(&b, (int32_t)(it->x * 32.0));
    pb_i32(&b, (int32_t)(it->y * 32.0));
    pb_i32(&b, (int32_t)(it->z * 32.0));
    pb_u8(&b, 0);                       /* pitch */
    pb_u8(&b, 0);                       /* yaw */
    pb_i32(&b, 1);                      /* data = 1 (Item 类型标准值) */
    /* 速度：1.8 Spawn Object 速度单位是 1/8000 block/tick，坐标 *4000 */
    pb_i16(&b, (int16_t)(it->vx * 4000.0));
    pb_i16(&b, (int16_t)(it->vy * 4000.0));
    pb_i16(&b, (int16_t)(it->vz * 4000.0));
    send_packet(to, &b);
}

/* Entity Metadata (0x1C)：指定 item 持有的方块（Slot 类型） */
static void send_item_metadata(mc_client_t *to, const item_ent_t *it)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x1C);
    pb_varint(&b, it->entity_id);
    /* EaglercraftX metadata 条目：单字节 (type<<5)|index，type=5 Slot、index=10 物品槽 */
    pb_u8(&b, (5 << 5) | 10);           /* = 0xAA */
    pb_i16(&b, (int16_t)it->block_id);  /* item ID（1.8 协议物品 id，grass=2） */
    pb_u8(&b, it->count > 0 ? it->count : 1);  /* count */
    pb_i16(&b, 0);                      /* damage = 0 */
    pb_u8(&b, 0);                       /* no NBT */
    pb_u8(&b, 0x7F);                    /* end */
    send_packet(to, &b);
}

/* Entity Teleport (0x18) 通用版：按 eid 发送任意实体位置 */
static void __attribute__((unused)) send_entity_teleport_eid (mc_client_t *to, int32_t eid,
                                     double x, double y, double z,
                                     uint8_t yaw, uint8_t pitch, bool on_ground)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x18);
    pb_varint(&b, eid);
    pb_i32(&b, (int32_t)(x * 32.0));
    pb_i32(&b, (int32_t)(y * 32.0));
    pb_i32(&b, (int32_t)(z * 32.0));
    pb_u8(&b, yaw);
    pb_u8(&b, pitch);
    pb_bool(&b, on_ground);
    send_packet(to, &b);
}

/* Entity Velocity (0x12)：速度单位 1/8000 block/tick */
static void send_entity_velocity(mc_client_t *to, int32_t eid, double vx, double vy, double vz)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x12);
    pb_varint(&b, eid);
    pb_i16(&b, (int16_t)(vx * 8000.0));
    pb_i16(&b, (int16_t)(vy * 8000.0));
    pb_i16(&b, (int16_t)(vz * 8000.0));
    send_packet(to, &b);
}

/* 向所有在线玩家广播实体速度 */
static void broadcast_entity_velocity(int32_t eid, double vx, double vy, double vz)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_entity_velocity(c, eid, vx, vy, vz);
    }
}

/* ---------------- 生物发包 ---------------- */
/* Spawn Mob (0x0F)：eid(VarInt) + type(UByte) + xyz(Int*32) + yaw/pitch/headYaw
 * + 速度(Short) + metadata(health@index6 float, 结束 0x7F) */
static void send_spawn_mob(mc_client_t *to, const mob_t *m)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0F);
    pb_varint(&b, m->entity_id);
    pb_u8(&b, (uint8_t)m->type);
    pb_i32(&b, (int32_t)(m->x * 32.0));
    pb_i32(&b, (int32_t)(m->y * 32.0));
    pb_i32(&b, (int32_t)(m->z * 32.0));
    pb_u8(&b, (uint8_t)(m->yaw * 256.0f / 360.0f));
    pb_u8(&b, (uint8_t)(m->pitch * 256.0f / 360.0f));
    pb_u8(&b, (uint8_t)(m->head_yaw * 256.0f / 360.0f));
    pb_i16(&b, (int16_t)(m->vx * 8000.0));
    pb_i16(&b, (int16_t)(m->vy * 8000.0));
    pb_i16(&b, (int16_t)(m->vz * 8000.0));
    /* metadata：EaglercraftX 风格 (type<<5)|index；health = index6 type3(float) */
    pb_u8(&b, (3 << 5) | 6);
    pb_f32(&b, m->health);
    pb_u8(&b, 0x7F);
    send_packet(to, &b);
}

/* Entity Metadata (0x1C)：更新生物血量 */
static void send_mob_health_meta(mc_client_t *to, const mob_t *m)
{
    uint8_t sbuf[24];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x1C);
    pb_varint(&b, m->entity_id);
    pb_u8(&b, (3 << 5) | 6);           /* health: type3 float, index6 */
    pb_f32(&b, m->health);
    pb_u8(&b, 0x7F);
    send_packet(to, &b);
}

/* Entity Status (0x1A)：eid 用 Int(4B)，status 2=受伤 3=死亡 */
static void send_entity_status(mc_client_t *to, int32_t eid, uint8_t status)
{
    uint8_t sbuf[12];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x1A);
    pb_i32(&b, eid);
    pb_u8(&b, status);
    send_packet(to, &b);
}

/* 向所有在线玩家广播实体状态 */
static void broadcast_entity_status(int32_t eid, uint8_t status)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_entity_status(c, eid, status);
    }
}

/* 向所有在线玩家广播 Spawn Mob */
static void broadcast_spawn_mob(const mob_t *m)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_spawn_mob(c, m);
    }
}

/* Destroy Entities (0x19) */
static void send_destroy_entities(mc_client_t *to, int32_t eid)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x19);
    pb_varint(&b, 1);
    pb_varint(&b, eid);
    send_packet(to, &b);
}

/* Collect Item (0x0D)：1.8 规范 = Collected(物品)在前, Collector(玩家)在后 */
static void send_collect_item(mc_client_t *collector, int32_t item_eid)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0D);
    pb_varint(&b, item_eid);              /* collected（物品） */
    pb_varint(&b, collector->entity_id);  /* collector（玩家） */
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_packet(c, &b);
    }
}

/* Set Slot (0x2F)：window=0(玩家背包), slot=热键栏0, Item(Slot 格式) */
static void send_set_slot(mc_client_t *c, int slot, int16_t item_id, int8_t count, int16_t damage)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, 0);                        /* window id = 0（玩家背包） */
    pb_i16(&b, (int16_t)slot);
    if (item_id <= 0) {
        pb_i16(&b, -1);                  /* 空槽 */
        send_packet(c, &b);
        return;
    }
    pb_i16(&b, item_id);
    pb_u8(&b, (uint8_t)count);
    pb_i16(&b, damage);
    pb_u8(&b, 0);                        /* 无 NBT */
    send_packet(c, &b);
}

static void give_item(mc_client_t *c, int16_t item_id, int8_t count);
/* 发送 Set Slot（指定窗口 id） */
static void send_set_slot_w(mc_client_t *c, int win_id, int slot, int16_t item_id, int8_t count, int16_t damage)
{
    /* 最后一道防线：绝不把无对应 Item 对象的 id 发给客户端 */
    if (item_id > 0 && !valid_item_id(item_id)) {
        ESP_LOGW(TAG, "SetSlot 拦截非法物品 id=%d slot=%d", item_id, slot);
        item_id = -1;
        count = 0;
    }
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, (uint8_t)win_id);
    pb_i16(&b, (int16_t)slot);
    if (item_id <= 0) { pb_i16(&b, -1); send_packet(c, &b); return; }
    pb_i16(&b, item_id); pb_u8(&b, (uint8_t)count); pb_i16(&b, damage); pb_u8(&b, 0);
    send_packet(c, &b);
}

/* ---------------- 标准 1.8 容器点击（服务端权威） ----------------
 * 逆向 classes.js 确认：C0EPacketClickWindow 的 clickedItem = 点击「前」被点槽位物品副本；
 * 客户端是乐观预测（EOM 先本地改），且该客户端没有 pending 事务队列。
 * 所以服务端必须自己用 button 跑标准 slotClick，并把结果（含光标）用 SetSlot 回发，
 * 否则客户端光标 hn 永远停在预测值 → 数量乱跳。 */
typedef struct { int16_t id; uint8_t cnt; uint16_t dmg; } stack_t;

/* MC1.8 普通点击(mode=0)：button 0=左键 1=右键。cursor/slot 均为输入输出。 */
static bool stack_click(stack_t *cursor, stack_t *slot, uint8_t button)
{
    bool c_empty = cursor->id <= 0;
    bool s_empty = slot->id <= 0;
    bool same = (!c_empty && !s_empty && cursor->id == slot->id && cursor->dmg == slot->dmg);

    if (button == 0) {                       /* 左键 */
        if (c_empty && !s_empty) {           /* 全部拿起 */
            *cursor = *slot;
            slot->id = 0; slot->cnt = 0; slot->dmg = 0;
            return true;
        } else if (!c_empty && s_empty) {    /* 全部放下 */
            *slot = *cursor;
            cursor->id = 0; cursor->cnt = 0; cursor->dmg = 0;
            return true;
        } else if (same) {                   /* 同类合并 */
            int total = (int)cursor->cnt + slot->cnt;
            if (total <= 64) {
                slot->cnt = (uint8_t)total;
                cursor->id = 0; cursor->cnt = 0; cursor->dmg = 0;
            } else {
                slot->cnt = 64;
                cursor->cnt = (uint8_t)(total - 64);
            }
            return true;
        } else if (!c_empty && !s_empty) {   /* 异类交换 */
            stack_t tmp = *slot; *slot = *cursor; *cursor = tmp;
            return true;
        }
    } else {                                  /* 右键 */
        if (c_empty && !s_empty) {           /* 拿起一半(ceil) */
            int n = (slot->cnt + 1) / 2;
            cursor->id = slot->id; cursor->dmg = slot->dmg; cursor->cnt = (uint8_t)n;
            slot->cnt = (uint8_t)(slot->cnt - n);
            if (slot->cnt == 0) { slot->id = 0; slot->dmg = 0; }
            return true;
        } else if (!c_empty && s_empty) {    /* 放一个 */
            slot->id = cursor->id; slot->dmg = cursor->dmg; slot->cnt = 1;
            if (--cursor->cnt == 0) { cursor->id = 0; cursor->dmg = 0; }
            return true;
        } else if (same && slot->cnt < 64) { /* 同类放一个 */
            slot->cnt++;
            if (--cursor->cnt == 0) { cursor->id = 0; cursor->dmg = 0; }
            return true;
        } else if (!same && !c_empty && !s_empty) { /* 异类交换 */
            stack_t tmp = *slot; *slot = *cursor; *cursor = tmp;
            return true;
        }
    }
    return false;
}

/* 回发光标物品：SetSlot(windowId=-1, slot=-1, cursor)。客户端据此纠正乐观预测的 hn 字段。 */
static void send_cursor_slot(mc_client_t *c)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, 0xFF);                         /* windowId = -1 */
    pb_i16(&b, -1);                          /* slot = -1 */
    if (c->cursor_id <= 0) {
        pb_i16(&b, -1);
    } else {
        pb_i16(&b, c->cursor_id);
        pb_u8(&b, (uint8_t)c->cursor_cnt);
        pb_i16(&b, 0);
        pb_u8(&b, 0);
    }
    send_packet(c, &b);
}

/* Use Bed (0x0A)：VarInt eid + packed blockPos(i64)。
 * 客户端收到后才会在床上播放“躺下”动画并认可睡觉，否则表现为“不能睡觉”。 */
static void send_use_bed(mc_client_t *c, int x, int y, int z)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0A);
    pb_varint(&b, c->entity_id);
    pb_position(&b, x, y, z);
    send_packet(c, &b);
}

/* Confirm Transaction (0x32)：u8 windowId + i16 actionNumber + bool accepted
 * EaglercraftX 客户端点击槽位后会在本地立即改显示，若在约 400ms 内收不到
 * 服务端的确认事务包，就用相同 actionNumber 回发一个 ClickWindow 回滚点击。
 * 不回确认 = 客户端和服务端各自改一份，表现为“数量乱跳、关闭后正常”。
 * 逆向依据：classes.js 的 Gjq(read)/CYr(write)/Ex6(process)。 */
static void send_confirm_transaction(mc_client_t *c, uint8_t win_id, int16_t action)
{
    uint8_t sbuf[8];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x32);
    pb_u8(&b, win_id);
    pb_i16(&b, action);
    pb_bool(&b, true);                 /* accepted */
    send_packet(c, &b);
}

/* 发送 Open Window（0x2D，EaglercraftX 格式）
 * u8 windowId + String inventoryType("minecraft:crafting_table")
 * + String title(JSON chat) + u8 slotCount(0=特殊GUI) */
static void send_open_window(mc_client_t *c, uint8_t win_id, uint8_t win_type,
                             const char *title, uint8_t slots)
{
    (void)win_type;                    /* inventoryType 固定为工作台字符串 */
    uint8_t sbuf[128];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2D);
    pb_u8(&b, win_id);
    /* String inventoryType */
    const char *itype = "minecraft:crafting_table";
    int il = (int)strlen(itype);
    pb_varint(&b, il);
    for (int i = 0; i < il; i++) pb_u8(&b, (uint8_t)itype[i]);
    /* String windowTitle（JSON chat） */
    int tl = (int)strlen(title);
    pb_varint(&b, tl);
    for (int i = 0; i < tl; i++) pb_u8(&b, (uint8_t)title[i]);
    pb_u8(&b, slots);                  /* EaglercraftX：特殊窗口槽数=0，客户端用内置布局 */
    /* 非 EntityHorse 不写 entityId（原版 readPacketData 只在马厩读它） */
    send_packet(c, &b);
}

/* 打开箱子窗口（0x2D，type="minecraft:container"，slotCount=27） */
static void send_open_chest(mc_client_t *c, uint8_t win_id, uint8_t slots)
{
    uint8_t sbuf[96];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2D);
    pb_u8(&b, win_id);
    pb_string(&b, "minecraft:container");
    pb_string(&b, "{\"text\":\"Chest\"}");
    pb_u8(&b, slots);
    send_packet(c, &b);
}

/* 3×3 配方（row-major: 0-2上行, 3-5中行, 6-8下行） */
typedef struct { int16_t in[9]; int16_t out_id; int8_t out_cnt; } recipe3x3_t;
static const recipe3x3_t s_recipes3[] = {
    /* ---- 基础（3×3 也要支持，客户端本地会预测，缺了就"闪现消失"）---- */
    { { 17,0,0, 0,0,0, 0,0,0 },       5,  4 },  /* 原木→木板×4 */
    { { 5,0,0, 5,0,0, 0,0,0 },       280, 4 },  /* 木板竖2→木棍×4 */
    { { 5,0,0, 0,5,0, 0,0,0 },       280, 4 },  /* 木板斜2→木棍×4 */
    { { 5,5,0, 5,5,0, 0,0,0 },        58, 1 },  /* 木板2×2→工作台 */
    { { 5,5,5, 5,5,5, 0,0,0 },        58, 1 },  /* 木板 3×2→工作台 */
    { { 263,0,0, 280,0,0, 0,0,0 },    50, 4 },  /* 煤+棍→火把×4 */
    /* ---- 工具 ---- */
    { { 5,5,5, 0,280,0, 0,280,0 },  270, 1 },  /* 木镐 */
    { { 4,4,4, 0,280,0, 0,280,0 },  274, 1 },  /* 石镐 */
    { { 5,5,0, 5,280,0, 0,280,0 },  271, 1 },  /* 木斧 */
    { { 4,4,0, 4,280,0, 0,280,0 },  275, 1 },  /* 石斧 */
    { { 0,5,0, 0,5,0,   0,280,0 },  268, 1 },  /* 木剑 */
    { { 0,4,0, 0,4,0,   0,280,0 },  272, 1 },  /* 石剑 */
    { { 5,5,5, 5,0,5,   5,5,5 },    54,  1 },  /* 箱子 */
    { { 4,4,4, 4,0,4,   4,4,4 },    61,  1 },  /* 炉子 */
    { { 266,266,266, 0,280,0, 0,280,0 }, 293, 1 },  /* 铁镐 */
    { { 266,266,0, 266,280,0, 0,280,0 }, 294, 1 },  /* 铁斧 */
    { { 0,266,0, 0,266,0,   0,280,0 },   276, 1 },  /* 铁剑 */
    { { 0,266,0, 0,280,0,   0,280,0 },   285, 1 },  /* 铁铲 */
};

static void wb_recalc_output(mc_client_t *c)
{
    int16_t g[9];
    for (int i = 0; i < 9; i++) g[i] = c->wb_id[i];
    int found = -1;
    for (int i = 0; i < (int)(sizeof(s_recipes3)/sizeof(s_recipes3[0])); i++) {
        int ok = 1;
        for (int k = 0; k < 9; k++) if (g[k] != s_recipes3[i].in[k]) { ok = 0; break; }
        if (ok) { found = i; break; }
    }
    if (found >= 0) {
        c->wb_out_id = s_recipes3[found].out_id;
        c->wb_out_cnt = s_recipes3[found].out_cnt;
        /* 不主动推送 slot0：EaglercraftX 客户端会本地预测合成结果并显示，
         * 服务端再发 SetSlot(win1,slot0) 覆盖 → 两者配方表不一致时产物"闪现消失"。
         * 改为客户端自己显示，服务端只在玩家取走时权威给物品（见 handle_click_wb slot0）。 */
    } else {
        c->wb_out_id = 0; c->wb_out_cnt = 0;
    }
}

static void open_workbench(mc_client_t *c)
{
    memset(c->wb_id, 0, sizeof(c->wb_id));
    memset(c->wb_cnt, 0, sizeof(c->wb_cnt));
    c->wb_out_id = 0; c->wb_out_cnt = 0;
    /* 光标物品跨窗口保留：客户端打开窗口时不会清空光标，服务端也不能清零 */
    c->wb_open = true;
    send_open_window(c, 1, 1, "{\"text\":\"Crafting\"}", 0);
    send_set_slot_w(c, 1, 0, -1, 0, 0);
    for (int i = 0; i < 9; i++) send_set_slot_w(c, 1, 1 + i, -1, 0, 0);
    for (int i = 9; i <= 35; i++) {
        int ws = 10 + (i - 9);
        send_set_slot_w(c, 1, ws, c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], 0);
    }
    for (int i = 0; i < 9; i++) {
        int ws = 37 + i;
        send_set_slot_w(c, 1, ws, c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], 0);
    }
    ESP_LOGI(TAG, "玩家 %d 打开工作台", c->entity_id);
}

static void close_workbench(mc_client_t *c)
{
    /* 先切回玩家背包窗口，回收物品回包走 wid=0 */
    c->wb_open = false;
    for (int i = 0; i < 9; i++) {
        if (c->wb_id[i] > 0) {
            give_item(c, c->wb_id[i], (int8_t)c->wb_cnt[i]);
            c->wb_id[i] = 0; c->wb_cnt[i] = 0;
        }
    }
    if (c->wb_out_id > 0) {
        give_item(c, c->wb_out_id, c->wb_out_cnt);
        c->wb_out_id = 0; c->wb_out_cnt = 0;
    }
    /* 光标上残留物品也要回收，避免关闭窗口时丢失 */
    if (c->cursor_id > 0) {
        give_item(c, c->cursor_id, c->cursor_cnt);
        c->cursor_id = 0; c->cursor_cnt = 0;
    }
}

/* 工作台槽归属：-1 输出/无效, 0 网格, 1 背包 */
static int wb_slot_region(int slot)
{
    if (slot >= 1 && slot <= 9) return 0;
    if (slot >= 10 && slot <= 45) return 1;
    return -1;
}

/* 读取工作台某槽物品（slot 1-9 网格, 10-36 主背包, 37-45 热键） */
static bool wb_slot_get(mc_client_t *c, int slot, int16_t *id, uint8_t *cnt)
{
    if (slot >= 1 && slot <= 9) {
        int i = slot - 1; *id = c->wb_id[i]; *cnt = c->wb_cnt[i]; return true;
    }
    if (slot >= 10 && slot <= 45) {
        int idx = (slot <= 36) ? (slot - 1) : (slot - 37);
        *id = c->inv_id[idx]; *cnt = c->inv_cnt[idx]; return true;
    }
    return false;
}

/* 写入工作台某槽并回发 SetSlot(wid=1) */
static void wb_slot_set(mc_client_t *c, int slot, int16_t id, uint8_t cnt)
{
    if (slot >= 1 && slot <= 9) {
        int i = slot - 1; c->wb_id[i] = id; c->wb_cnt[i] = cnt;
    } else if (slot >= 10 && slot <= 45) {
        int idx = (slot <= 36) ? (slot - 1) : (slot - 37);
        c->inv_id[idx] = id; c->inv_cnt[idx] = cnt;
    }
    send_set_slot_w(c, 1, slot, id > 0 ? id : -1, (int8_t)cnt, 0);
}

/* ---------------- 箱子窗口 ---------------- */
static chest_t *chest_at(int x, int y, int z, bool create)
{
    for (int i = 0; i < MAX_CHESTS; i++) {
        chest_t *ch = &s_chests[i];
        if (ch->used && ch->x == x && ch->y == y && ch->z == z) return ch;
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_CHESTS; i++) {
        chest_t *ch = &s_chests[i];
        if (!ch->used) {
            memset(ch, 0, sizeof(*ch));
            ch->used = true; ch->x = x; ch->y = y; ch->z = z;
            return ch;
        }
    }
    return NULL;                 /* 箱子数量已满 */
}

static void open_chest(mc_client_t *c, int x, int y, int z)
{
    chest_t *ch = chest_at(x, y, z, true);
    if (!ch) { send_chat(c, "{\"text\":\"箱子数量已达上限\",\"color\":\"red\"}"); return; }
    c->chest_open = true;
    c->chest_x = x; c->chest_y = y; c->chest_z = z;
    /* 光标物品跨窗口保留，避免与客户端显示数量不一致 */
    send_open_chest(c, 2, 27);
    /* 先推箱子 27 格 */
    for (int i = 0; i < 27; i++) {
        send_set_slot_w(c, 2, i, ch->id[i] > 0 ? ch->id[i] : -1, (int8_t)ch->cnt[i], (int16_t)ch->dmg[i]);
    }
    /* 背包主 9-35 → slot 27-53；热键 0-8 → slot 54-62 */
    for (int i = 9; i < 36; i++) {
        send_set_slot_w(c, 2, 27 + (i - 9), c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], (int16_t)c->inv_dmg[i]);
    }
    for (int i = 0; i < 9; i++) {
        send_set_slot_w(c, 2, 54 + i, c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], (int16_t)c->inv_dmg[i]);
    }
    ESP_LOGI(TAG, "玩家 %d 打开箱子 (%d,%d,%d)", c->entity_id, x, y, z);
}

static void close_chest(mc_client_t *c)
{
    if (c->cursor_id > 0) {
        give_item(c, c->cursor_id, (int8_t)c->cursor_cnt);
        c->cursor_id = 0; c->cursor_cnt = 0;
    }
    c->chest_open = false;
    save_chests();
}

/* 箱子窗口某槽读写：0-26 箱子, 27-53 背包主, 54-62 热键 */
static bool chest_slot_get(mc_client_t *c, int slot, int16_t *id, uint8_t *cnt, uint16_t *dmg)
{
    chest_t *ch = chest_at(c->chest_x, c->chest_y, c->chest_z, false);
    if (!ch) return false;
    if (slot >= 0 && slot <= 26) { *id = ch->id[slot]; *cnt = ch->cnt[slot]; *dmg = ch->dmg[slot]; return true; }
    if (slot >= 27 && slot <= 53) { int i = slot - 27 + 9; *id = c->inv_id[i]; *cnt = c->inv_cnt[i]; *dmg = c->inv_dmg[i]; return true; }
    if (slot >= 54 && slot <= 62) { int i = slot - 54; *id = c->inv_id[i]; *cnt = c->inv_cnt[i]; *dmg = c->inv_dmg[i]; return true; }
    return false;
}

static void chest_slot_set(mc_client_t *c, int slot, int16_t id, uint8_t cnt, uint16_t dmg)
{
    chest_t *ch = chest_at(c->chest_x, c->chest_y, c->chest_z, false);
    if (!ch) return;
    if (slot >= 0 && slot <= 26) { ch->id[slot] = id; ch->cnt[slot] = cnt; ch->dmg[slot] = dmg; }
    else if (slot >= 27 && slot <= 53) { int i = slot - 27 + 9; c->inv_id[i] = id; c->inv_cnt[i] = cnt; c->inv_dmg[i] = dmg; }
    else if (slot >= 54 && slot <= 62) { int i = slot - 54; c->inv_id[i] = id; c->inv_cnt[i] = cnt; c->inv_dmg[i] = dmg; }
    send_set_slot_w(c, 2, slot, id > 0 ? id : -1, (int8_t)cnt, (int16_t)dmg);
}

/* 箱子槽位普通点击：服务端权威标准 slotClick（按左右键算，不靠 held 猜） */
static void chest_apply_click(mc_client_t *c, int slot, uint8_t button)
{
    int16_t sid; uint8_t scnt; uint16_t sdmg;
    if (!chest_slot_get(c, slot, &sid, &scnt, &sdmg)) return;

    stack_t cursor = { c->cursor_id, c->cursor_cnt, 0 };
    stack_t sl = { sid, scnt, sdmg };
    if (!stack_click(&cursor, &sl, button)) return;

    chest_slot_set(c, slot, sl.id, sl.cnt, sl.dmg);
    c->cursor_id = cursor.id; c->cursor_cnt = cursor.cnt;
}

static void handle_click_chest(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                               int16_t held_id, int8_t held_cnt)
{
    (void)held_id; (void)held_cnt;   /* 服务端权威算法不需要客户端回传的 clickedItem */
    if (slot < 0 || slot > 62) return;

    if (mode == 1) {   /* shift：快速移动 */
        int16_t sid; uint8_t scnt; uint16_t sdmg;
        if (!chest_slot_get(c, slot, &sid, &scnt, &sdmg)) return;
        if (slot <= 26 && sid > 0) {         /* 箱子→背包 */
            give_item(c, sid, (int8_t)scnt);
            chest_slot_set(c, slot, 0, 0, 0);
        } else if (slot >= 27 && sid > 0) {  /* 背包→箱子 */
            chest_t *ch = chest_at(c->chest_x, c->chest_y, c->chest_z, false);
            if (ch) {
                for (int i = 0; i < 27 && scnt > 0; i++) {
                    if (ch->id[i] == sid && ch->cnt[i] < 64) {
                        int add = 64 - ch->cnt[i]; if (add > scnt) add = scnt;
                        ch->cnt[i] += add; scnt -= add;
                        chest_slot_set(c, i, ch->id[i], ch->cnt[i], ch->dmg[i]);
                    }
                }
                for (int i = 0; i < 27 && scnt > 0; i++) {
                    if (ch->id[i] == 0) { chest_slot_set(c, i, sid, scnt, sdmg); scnt = 0; }
                }
                chest_slot_set(c, slot, scnt > 0 ? sid : 0, scnt, sdmg);
            }
        }
        return;
    }

    /* 拖拽 mode 5/6 已由 handle_drag 在 case 0x0E 统一接管 */
    if (mode != 0) return;
    chest_apply_click(c, slot, button);
}

/* 工作台槽位普通点击：服务端权威标准 slotClick（按左右键算，不靠 held 猜）。
 * 改动合成格(1-9)后重算输出。 */
static void wb_apply_click(mc_client_t *c, int slot, uint8_t button)
{
    int16_t sid; uint8_t scnt;
    if (!wb_slot_get(c, slot, &sid, &scnt)) return;

    stack_t cursor = { c->cursor_id, c->cursor_cnt, 0 };
    stack_t sl = { sid, scnt, 0 };
    if (!stack_click(&cursor, &sl, button)) return;

    wb_slot_set(c, slot, sl.id, sl.cnt);
    c->cursor_id = cursor.id; c->cursor_cnt = cursor.cnt;
    if (wb_slot_region(slot) == 0) wb_recalc_output(c);
}

static void handle_click_wb(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                            int16_t held_id, int8_t held_cnt)
{
    ESP_LOGI(TAG, "[wb click] slot=%d btn=%d mode=%d held=%d x%d cursor=%d x%d",
             slot, button, mode, held_id, held_cnt, c->cursor_id, c->cursor_cnt);

    /* shift 点击：快速取走合成结果 / 把合成格材料收回背包 */
    if (mode == 1) {
        if (slot == 0 && c->wb_out_id > 0) {
            give_item(c, c->wb_out_id, c->wb_out_cnt);
            for (int i = 0; i < 9; i++) {
                if (c->wb_id[i] > 0) {
                    c->wb_cnt[i]--;
                    if (c->wb_cnt[i] <= 0) { c->wb_id[i] = 0; c->wb_cnt[i] = 0; }
                    send_set_slot_w(c, 1, 1 + i, c->wb_id[i] > 0 ? c->wb_id[i] : -1,
                                     (int8_t)c->wb_cnt[i], 0);
                }
            }
            c->wb_out_id = 0; c->wb_out_cnt = 0;
            wb_recalc_output(c);
        } else if (slot >= 1 && slot <= 9) {
            int i = slot - 1;
            if (c->wb_id[i] > 0) {
                give_item(c, c->wb_id[i], (int8_t)c->wb_cnt[i]);
                c->wb_id[i] = 0; c->wb_cnt[i] = 0;
                send_set_slot_w(c, 1, slot, -1, 0, 0);
                wb_recalc_output(c);
            }
        }
        return;
    }

    /* 拖拽 mode 5/6 已由 handle_drag 在 case 0x0E 统一接管 */
    if (mode != 0) return;

    /* 输出槽 slot 0：光标为空时取走结果到光标（标准行为），并消耗每格材料 1 个。
     * held(cid/ccnt)=点击前 slot0 的物品（客户端预测产物）。服务端配方表没有该配方时
     * 用 held 兜底，保证客户端显示能取走、不闪。 */
    if (slot == 0) {
        if (c->cursor_id == 0) {
            int16_t oid = c->wb_out_id > 0 ? c->wb_out_id : held_id;
            int8_t ocnt = c->wb_out_id > 0 ? c->wb_out_cnt : held_cnt;
            if (oid > 0) {
                /* 消耗每格材料 1 个 */
                for (int i = 0; i < 9; i++) {
                    if (c->wb_id[i] > 0) {
                        c->wb_cnt[i]--;
                        if (c->wb_cnt[i] <= 0) { c->wb_id[i] = 0; c->wb_cnt[i] = 0; }
                        send_set_slot_w(c, 1, 1 + i, c->wb_id[i] > 0 ? c->wb_id[i] : -1,
                                         (int8_t)c->wb_cnt[i], 0);
                    }
                }
                c->wb_out_id = 0; c->wb_out_cnt = 0;
                c->cursor_id = oid; c->cursor_cnt = (uint8_t)ocnt;
                wb_recalc_output(c);
                ESP_LOGI(TAG, "工作台取走 %d×%d", oid, ocnt);
            }
        }
        return;
    }

    wb_apply_click(c, slot, button);
}

/* 背包 index → 窗口槽：工作台窗口(37-45 热键,10-36 主背包) / 玩家窗口(36-44 热键,9-35 主背包) */
static int inv_index_to_slot(mc_client_t *c, int idx)
{
    if (c->wb_open) return idx < 9 ? 37 + idx : idx + 1;
    return idx < 9 ? 36 + idx : idx;
}

static void push_inv_slot(mc_client_t *c, int idx, int16_t id, int8_t cnt)
{
    int slot = inv_index_to_slot(c, idx);
    if (c->wb_open) send_set_slot_w(c, 1, slot, id > 0 ? id : -1, cnt, 0);
    else send_set_slot(c, slot, id > 0 ? id : -1, cnt, 0);
}

/* 拾取入包：优先堆叠（上限 64），否则空槽 */
static void give_item(mc_client_t *c, int16_t item_id, int8_t count)
{
    if (item_id <= 0 || !valid_item_id(item_id)) {
        ESP_LOGW(TAG, "give_item 拒绝非法物品 id=%d", item_id);
        return;
    }
    for (int i = 0; i < 36 && count > 0; i++) {
        if (c->inv_id[i] == item_id && c->inv_cnt[i] > 0 && c->inv_cnt[i] < 64) {
            int add = 64 - c->inv_cnt[i];
            if (add > count) add = count;
            c->inv_cnt[i] = (uint8_t)(c->inv_cnt[i] + add);
            count = (int8_t)(count - add);
            push_inv_slot(c, i, item_id, (int8_t)c->inv_cnt[i]);
        }
    }
    for (int i = 0; i < 36 && count > 0; i++) {
        if (c->inv_id[i] == 0) {
            c->inv_id[i] = item_id;
            c->inv_cnt[i] = (uint8_t)count;
            push_inv_slot(c, i, item_id, count);
            return;
        }
    }
    ESP_LOGW(TAG, "玩家 %d 背包已满，物品 %d 丢弃", c->entity_id, item_id);
}

/* ---------------- 随身 2×2 合成 ---------------- */
/* 配方（左上0 右上1 左下2 右下3；in 每格 1 个，0=空） */
typedef struct {
    int16_t in[4];
    int16_t out_id;
    int8_t  out_cnt;
} recipe_t;

static const recipe_t s_recipes[] = {
    { { 17,  0, 0,  0  }, 5,   4 },   /* 原木→木板×4 */
    { { 5,   0, 5,  0  }, 280, 4 },   /* 木板竖→木棍×4 */
    { { 5,   5, 5,  5  }, 58,  1 },   /* 木板2×2→工作台 */
    { { 263, 0, 280, 0 }, 50,  4 },   /* 煤+木棍→火把×4 */
};

/* 窗口槽读取/写入（窗口 0 玩家背包） */
static void slot_get(mc_client_t *c, int slot, int16_t *id, uint8_t *cnt)
{
    if (slot == 0) { *id = c->out_id; *cnt = (uint8_t)c->out_cnt; }
    else if (slot >= 1 && slot <= 4) { *id = c->cg_id[slot - 1]; *cnt = c->cg_cnt[slot - 1]; }
    else if (slot >= 9 && slot <= 44) {
        int idx = (slot <= 35) ? slot : slot - 36;
        *id = c->inv_id[idx]; *cnt = c->inv_cnt[idx];
    } else { *id = 0; *cnt = 0; }
}

static void slot_set(mc_client_t *c, int slot, int16_t id, uint8_t cnt, bool push)
{
    if (slot >= 1 && slot <= 4) { c->cg_id[slot - 1] = id; c->cg_cnt[slot - 1] = cnt; }
    else if (slot >= 9 && slot <= 44) {
        int idx = (slot <= 35) ? slot : slot - 36;
        c->inv_id[idx] = id; c->inv_cnt[idx] = cnt;
    }
    if (push) send_set_slot(c, slot, id > 0 ? id : -1, (int8_t)cnt, 0);
}

/* 重算合成输出并推送 slot 0（含 4 方向旋转匹配） */
static void recalc_output(mc_client_t *c)
{
    int16_t g[4];
    for (int i = 0; i < 4; i++) g[i] = c->cg_id[i];
    int found = -1;
    for (int r = 0; r < 4 && found < 0; r++) {
        int map[4];
        switch (r) {
        case 0: map[0]=0; map[1]=1; map[2]=2; map[3]=3; break;
        case 1: map[0]=1; map[1]=3; map[2]=0; map[3]=2; break;  /* 270° */
        case 2: map[0]=3; map[1]=2; map[2]=1; map[3]=0; break;  /* 180° */
        case 3: map[0]=2; map[1]=0; map[2]=3; map[3]=1; break;  /* 90° */
        }
        for (int i = 0; i < (int)(sizeof(s_recipes) / sizeof(s_recipes[0])); i++) {
            int ok = 1;
            for (int k = 0; k < 4; k++) {
                if (g[k] != s_recipes[i].in[map[k]]) { ok = 0; break; }
            }
            if (ok) { found = i; break; }
        }
    }
    if (found >= 0) {
        c->out_id = s_recipes[found].out_id;
        c->out_cnt = s_recipes[found].out_cnt;
        send_set_slot(c, 0, c->out_id, c->out_cnt, 0);
    } else {
        c->out_id = 0; c->out_cnt = 0;
        send_set_slot(c, 0, -1, 0, 0);
    }
}

/* ---------------- MC1.8 标准拖拽分发 ----------------
 * 逆向 classes.js 的 EOM()：mode=5/6 是拖拽状态机：
 *   btn=0(slot=-999) 开始；btn=1 经过槽位（仅加入 dragSlots，不改物品）；
 *   btn=2(slot=-999) 结束，此刻才把光标物品分给 dragSlots。
 * 客户端本地预测：左键(mode5)=均分；右键(mode6)=每格1个。
 * 旧代码在每个 btn=1 就放 1 个 → 与客户端预测不符 → 数量乱跳、关闭后正常。
 * 服务端同样在 btn=2 一次性分配，逐槽回发 SetSlot。 */
static bool drag_slot_get(mc_client_t *c, uint8_t win, int slot,
                          int16_t *id, uint8_t *cnt, uint16_t *dmg)
{
    *dmg = 0;
    if (win == 0) { slot_get(c, slot, id, cnt); return true; }
    if (win == 1) return wb_slot_get(c, slot, id, cnt);
    if (win == 2) return chest_slot_get(c, slot, id, cnt, dmg);
    return false;
}

static void drag_slot_set(mc_client_t *c, uint8_t win, int slot,
                          int16_t id, uint8_t cnt, uint16_t dmg)
{
    if (win == 0) slot_set(c, slot, id, cnt, true);
    else if (win == 1) wb_slot_set(c, slot, id, cnt);
    else if (win == 2) chest_slot_set(c, slot, id, cnt, dmg);
}

static bool handle_drag(mc_client_t *c, uint8_t wid, int16_t slot,
                        uint8_t button, uint8_t mode)
{
    if (mode != 5 && mode != 6) return false;   /* 非拖拽，交回普通点击 */

    if (button == 0) {                           /* 拖拽开始 */
        c->dragging = true;
        c->drag_mode = mode;
        c->drag_win = wid;
        c->drag_count = 0;
        return true;
    }
    if (!c->dragging) return true;

    if (button == 1) {                           /* 经过槽位：仅记录 */
        if (slot >= 0 && c->drag_count < 64) {
            for (int i = 0; i < c->drag_count; i++) {
                if (c->drag_slots[i] == slot) return true;   /* 去重 */
            }
            c->drag_slots[c->drag_count++] = (int16_t)slot;
        }
        return true;
    }

    if (button == 2) {                           /* 拖拽结束：统一分配 */
        int n = c->drag_count;
        c->dragging = false;
        c->drag_count = 0;
        ESP_LOGI(TAG, "[drag end] mode=%d win=%d slots=%d cursor=%d x%d",
                 c->drag_mode, c->drag_win, n, c->cursor_id, c->cursor_cnt);
        if (n <= 0 || c->cursor_id <= 0 || c->cursor_cnt <= 0) return true;

        int16_t cid = c->cursor_id;
        uint8_t ccnt = c->cursor_cnt;
        int base = ccnt / n;                     /* 左键均分基数 */
        int extra = ccnt % n;                    /* 余数给前几格 */
        int put_total = 0;

        for (int k = 0; k < n; k++) {
            int16_t sid; uint8_t scnt; uint16_t sdmg;
            if (!drag_slot_get(c, c->drag_win, c->drag_slots[k], &sid, &scnt, &sdmg)) continue;
            if (sid != 0 && sid != cid) continue;            /* 异类槽跳过 */
            int want = (c->drag_mode == 6) ? 1 : (base + (k < extra ? 1 : 0));
            int room = 64 - (int)scnt;
            if (want > room) want = room;
            if (want <= 0) continue;
            drag_slot_set(c, c->drag_win, c->drag_slots[k], cid,
                          (uint8_t)(scnt + want), sdmg);
            put_total += want;
        }
        ccnt = (uint8_t)(ccnt - put_total);
        c->cursor_cnt = ccnt;
        if (ccnt == 0) c->cursor_id = 0;
        /* 合成网格变化要重算输出 */
        if (c->drag_win == 0) recalc_output(c);
        else if (c->drag_win == 1) wb_recalc_output(c);
        ESP_LOGI(TAG, "[drag end] 分配 %d 个，光标余 %d x%d", put_total, c->cursor_id, c->cursor_cnt);
        return true;
    }
    return true;
}

/* 拿走合成结果：扣材料、清输出、重算；out_id/out_cnt 返回结果 */
static void craft_take_result(mc_client_t *c, int16_t *out_id, int8_t *out_cnt)
{
    *out_id = c->out_id;
    *out_cnt = c->out_cnt;
    ESP_LOGI(TAG, "[craft] take: out=%d x%d | before grid: [%d/%d %d/%d %d/%d %d/%d]",
             c->out_id, c->out_cnt,
             c->cg_id[0], c->cg_cnt[0], c->cg_id[1], c->cg_cnt[1],
             c->cg_id[2], c->cg_cnt[2], c->cg_id[3], c->cg_cnt[3]);
    for (int i = 0; i < 4; i++) {
        if (c->cg_id[i] > 0) {
            c->cg_cnt[i]--;
            if (c->cg_cnt[i] <= 0) { c->cg_id[i] = 0; c->cg_cnt[i] = 0; }
            send_set_slot(c, 1 + i, c->cg_id[i] > 0 ? c->cg_id[i] : -1, (int8_t)c->cg_cnt[i], 0);
        }
    }
    c->out_id = 0; c->out_cnt = 0;
    recalc_output(c);
    ESP_LOGI(TAG, "[craft] after grid: [%d/%d %d/%d %d/%d %d/%d] out=%d x%d",
             c->cg_id[0], c->cg_cnt[0], c->cg_id[1], c->cg_cnt[1],
             c->cg_id[2], c->cg_cnt[2], c->cg_id[3], c->cg_cnt[3],
             c->out_id, c->out_cnt);
}

/* 窗口点击处理（窗口 0）
 * 关键：clickedItem(held_id) = 操作后光标物品。
 *   held > 0  = 操作后光标有物 = 刚从槽拿起 → 槽清空，cursor = held
 *   held = -1 = 操作后光标空   = 刚把光标放下 → 槽 = cursor，cursor 清空
 */
static void handle_click(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                         int16_t held_id, int8_t held_cnt)
{
    ESP_LOGI(TAG, "[click] slot=%d btn=%d mode=%d held=%d x%d cursor=%d x%d out=%d",
             slot, button, mode, held_id, held_cnt, c->cursor_id, c->cursor_cnt, c->out_id);
    if (slot < 0 || slot > 44) return;
    if (slot >= 5 && slot <= 8) return;      /* 盔甲槽暂不支持 */

    /* shift 点击（mode 1）：快速移动 */
    if (mode == 1) {
        if (slot == 0 && c->out_id > 0) {
            int16_t oid; int8_t ocnt;
            craft_take_result(c, &oid, &ocnt);
            give_item(c, oid, ocnt);
            ESP_LOGI(TAG, "shift 合成：%d×%d 入背包", oid, ocnt);
        } else if (slot >= 1 && slot <= 4 && c->cg_id[slot - 1] > 0) {
            give_item(c, c->cg_id[slot - 1], (int8_t)c->cg_cnt[slot - 1]);
            c->cg_id[slot - 1] = 0; c->cg_cnt[slot - 1] = 0;
            send_set_slot(c, slot, -1, 0, 0);
            recalc_output(c);
        }
        return;
    }

    /* 拖拽 mode 5/6 已由 handle_drag 在 case 0x0E 统一接管 */
    if (mode != 0) return;

    /* 输出槽（slot 0）特殊：光标为空时点它拿走结果（服务端权威），消耗材料 */
    if (slot == 0) {
        if (c->out_id > 0 && c->cursor_id == 0) {
            int16_t oid; int8_t ocnt;
            craft_take_result(c, &oid, &ocnt);
            c->cursor_id = oid;
            c->cursor_cnt = ocnt;
            ESP_LOGI(TAG, "取走合成结果 %d×%d → cursor", oid, ocnt);
        }
        return;
    }

    /* 普通槽（slot 1-4, 9-44）：服务端权威标准 slotClick */
    int16_t sid; uint8_t scnt;
    slot_get(c, slot, &sid, &scnt);
    stack_t cursor = { c->cursor_id, c->cursor_cnt, 0 };
    stack_t sl = { sid, scnt, 0 };
    if (!stack_click(&cursor, &sl, button)) return;
    slot_set(c, slot, sl.id, sl.cnt, true);
    c->cursor_id = cursor.id; c->cursor_cnt = cursor.cnt;
    if (slot >= 1 && slot <= 4) recalc_output(c);
}

/* 销毁实体并广播 */
static void broadcast_destroy_entity(int32_t eid)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_destroy_entities(c, eid);
    }
}

/* 统一伤害入口：扣血 + 无敌帧 + 发包 + 死亡重生 */
static void deal_damage(mc_client_t *c, float amount, const char *reason)
{
    uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
    if (now - c->last_damage_ms < INVULN_MS) return;
    c->last_damage_ms = now;
    c->health -= amount;
    send_update_health(c);
    if (amount > 0 && reason) {
        char msg[96];
        snprintf(msg, sizeof(msg), "{\"text\":\"%s\",\"color\":\"red\"}", reason);
        send_chat(c, msg);
    }
    if (c->health <= 0) {
        c->health = MAX_HEALTH;
        c->hunger = MAX_HUNGER;
        c->saturation = 5.0f;
        c->air = MAX_AIR;
        c->pos_x = mc_world_spawn_x() + 0.5;
        c->pos_y = mc_world_spawn_y() + 1.1;
        c->pos_z = mc_world_spawn_z() + 0.5;
        c->fall_tracking = false;
        send_pos_look(c);
        send_update_health(c);
        send_chat(c, "{\"text\":\"你死了，已在出生点重生\",\"color\":\"red\"}");
    }
}

/* 摔落追踪：在位置更新时调用（新坐标已写入 c） */
static void track_fall(mc_client_t *c)
{
    if (!c->on_ground) {
        if (!c->fall_tracking) {
            c->fall_tracking = true;
            c->fall_start_y = c->pos_y;
        } else if (c->pos_y > c->fall_start_y) {
            c->fall_start_y = c->pos_y;   /* 记录轨迹最高点 */
        }
    } else if (c->fall_tracking) {
        double fall = c->fall_start_y - c->pos_y;
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
        /* 进服 8 秒内不结算摔落：客户端加载区块时会从默认高度短暂下坠，
         * 不能把这段位移算成摔落伤害，否则一进服就被摔死 */
        if (fall > 3.0 && now >= c->join_grace_ms) {
            float dmg = (float)(fall - 3.0);
            char msg[80];
            snprintf(msg, sizeof(msg), "你摔落了 %.1f 格", fall);
            deal_damage(c, dmg, msg);
        }
        c->fall_tracking = false;
    }
}

/* 玩家位置更新时检测拾取（距离 < 1.5 格） */
static void try_pickup_items(mc_client_t *c)
{
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        item_ent_t *it = &s_items[i];
        if (!it->active) continue;
        double dx = c->pos_x - it->x;
        double dy = c->pos_y - it->y;
        double dz = c->pos_z - it->z;
        if (dx * dx + dy * dy + dz * dz < 1.5 * 1.5) {
            int32_t eid = it->entity_id;
            send_collect_item(c, eid);
            broadcast_destroy_entity(eid);
            give_item(c, (int16_t)it->block_id, it->count > 0 ? (int8_t)it->count : 1);
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d x%d", c->entity_id, eid, it->block_id, it->count);
        }
    }
}

/* 向所有在线玩家广播新掉落物 */
static void broadcast_spawn_item(const item_ent_t *it)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) {
            send_spawn_item(c, it);
            send_item_metadata(c, it);
        }
    }
}

/* 新挖的方块生成掉落物 */
static void spawn_dropped_item(int bx, int by, int bz, uint16_t block_id, uint8_t count)
{
    if (block_id == 0 || !valid_item_id((int16_t)block_id)) {
        ESP_LOGW(TAG, "拒绝生成非法物品 id=%d（会导致客户端 null.edv 崩溃）", block_id);
        return;
    }
    /* 找空位 */
    int slot = -1;
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        if (!s_items[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        /* 复用最老的 */
        slot = 0;
        /* 先通知旧实体销毁 */
        int32_t old = s_items[slot].entity_id;
        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
            mc_client_t *c = &mc_ws_clients[i];
            if (c->active && c->state == CS_MC_PLAY) send_destroy_entities(c, old);
        }
    }
    item_ent_t *it = &s_items[slot];
    it->active = true;
    it->entity_id = s_next_item_eid++;
    it->x = bx + 0.5;
    it->y = by + 0.30;
    it->z = bz + 0.5;
    /* 轻微随机水平初速 + 向上初速（物理感） */
    uint32_t seed = (uint32_t)(it->entity_id * 2654435761u);
    it->vx = (((seed >> 8) & 0xFF) / 255.0 - 0.5) * 0.12;
    it->vz = (((seed >> 16) & 0xFF) / 255.0 - 0.5) * 0.12;
    it->vy = 0.12;
    it->on_ground = false;
    it->block_id = block_id;
    it->count = count > 0 ? count : 1;
    it->born_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    it->last_phys_ms = it->born_ms;
    ESP_LOGI(TAG, "掉落物 spawn eid=%d block=%d x%d at (%d,%d,%d)", it->entity_id, block_id, it->count, bx, by, bz);
    broadcast_spawn_item(it);
}

/* 清理过期掉落物 */
static void reap_items(uint32_t now_ms)
{
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        if (s_items[i].active && now_ms - s_items[i].born_ms > ITEM_LIFETIME_MS) {
            int32_t eid = s_items[i].entity_id;
            for (int k = 0; k < MC_WS_MAX_CLIENTS; k++) {
                mc_client_t *c = &mc_ws_clients[k];
                if (c->active && c->state == CS_MC_PLAY) send_destroy_entities(c, eid);
            }
            s_items[i].active = false;
        }
    }
}

/* 掉落物物理：重力 + 落地弹跳，按固定步长推进 */
static void step_item_physics(uint32_t now_ms)
{
    const double GRAVITY = 18.0;        /* 格/秒² */
    const double BOUNCE  = 0.35;        /* 弹跳系数 */
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        item_ent_t *it = &s_items[i];
        if (!it->active) continue;
        uint32_t dt = now_ms - it->last_phys_ms;
        if (dt < TICK_MS) continue;
        if (dt > 200) dt = 200;         /* 防止长时间挂起后大跳 */
        it->last_phys_ms = now_ms;
        double dts = dt / 1000.0;

        it->vy -= GRAVITY * dts;
        double ny = it->y + it->vy * dts;
        it->x += it->vx * dts;
        it->z += it->vz * dts;

        /* 地面碰撞：检查落点格子下方的方块 */
        int bx = (int)floor(it->x), bz = (int)floor(it->z);
        int ground_y = (int)floor(ny - 0.10);
        uint16_t below = mc_world_get_block(bx, ground_y, bz);
        uint16_t atpos = mc_world_get_block(bx, (int)floor(ny + 0.10), bz);
        if (((below >> 4) != B_AIR && (below >> 4) != B_WATER) ||
            ((atpos >> 4) != B_AIR && (atpos >> 4) != B_WATER)) {
            ny = ground_y + 1.10;
            if (it->vy < -0.5) {
                it->vy = -it->vy * BOUNCE;      /* 弹起 */
                it->vx *= 0.7; it->vz *= 0.7;
            } else {
                it->vy = 0; it->vx = 0; it->vz = 0;
                it->on_ground = true;
            }
        } else {
            it->on_ground = false;
        }
        it->y = ny;

        /* 落到虚空则销毁 */
        if (it->y < -8.0) {
            broadcast_destroy_entity(it->entity_id);
            it->active = false;
            continue;
        }
        /* 广播速度（客户端据此做插值移动） */
        if (!it->on_ground) {
            broadcast_entity_velocity(it->entity_id, it->vx, it->vy, it->vz);
        }
    }
}

/* ---------------- 生物逻辑 ---------------- */
static const mob_def_t *mob_def(int type)
{
    for (size_t i = 0; i < sizeof(s_mob_defs)/sizeof(s_mob_defs[0]); i++) {
        if (s_mob_defs[i].type == type) return &s_mob_defs[i];
    }
    return NULL;
}

/* 找最近的在线玩家索引（超出范围返回 -1） */
static int nearest_player(double x, double y, double z, double max_dist)
{
    int best = -1; double bestd = max_dist * max_dist;
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (!c->active || c->state != CS_MC_PLAY) continue;
        double dx = c->pos_x - x, dy = c->pos_y - y, dz = c->pos_z - z;
        double d = dx*dx + dy*dy + dz*dz;
        if (d < bestd) { bestd = d; best = i; }
    }
    return best;
}

/* 找可站立地面高度（从 max_y 往下扫第一个实心方块顶面） */
static int surface_y(int x, int z, int max_y)
{
    for (int y = max_y; y >= 0; y--) {
        uint16_t b = mc_world_get_block(x, y, z) >> 4;
        if (b != B_AIR && b != B_WATER && b != B_LEAVES) return y + 1;
    }
    return -1;
}

/* 生物当前脚下地面高度；用于每 tick 贴地，避免腾空/穿地 */
static int mob_ground_y(const mob_t *m)
{
    int gx = (int)floor(m->x);
    int gz = (int)floor(m->z);
    int max_y = (int)floor(m->y) + 1;
    if (max_y > 31) max_y = 31;      /* 世界 y0..31，生物贴地上限 */
    if (max_y < 0) return -1;
    return surface_y(gx, gz, max_y);
}

/* 生成一只生物 */
static void spawn_mob(int type, double x, double y, double z)
{
    if (!mob_def(type)) return;
    int slot = -1;
    for (int i = 0; i < MAX_MOBS; i++) if (!s_mobs[i].active) { slot = i; break; }
    if (slot < 0) return;
    mob_t *m = &s_mobs[slot];
    memset(m, 0, sizeof(*m));
    m->active = true;
    m->entity_id = s_next_mob_eid++;
    m->type = type;
    m->hostile = mob_def(type)->hostile;
    m->x = x; m->y = y; m->z = z;
    m->health = m->max_health = mob_def(type)->hp;
    m->target_idx = -1;
    m->born_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    m->last_ai_ms = m->born_ms;
    m->on_ground = true;
    broadcast_spawn_mob(m);
    ESP_LOGI(TAG, "spawn mob type=%d eid=%d at (%.1f,%.1f,%.1f)", type, m->entity_id, x, y, z);
}

/* 销毁生物并广播 */
static void destroy_mob(mob_t *m)
{
    broadcast_destroy_entity(m->entity_id);
    m->active = false;
}

/* 生物死亡掉落 */
static void mob_drop(const mob_t *m)
{
    int16_t drop = 0; uint8_t cnt = 1;
    switch (m->type) {
    case ET_PIG:      drop = 319; cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_COW:      drop = 519; cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_SHEEP:    drop = 35;  cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_CHICKEN:  drop = 288; cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_ZOMBIE:   drop = 367; cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_SKELETON: drop = 352; cnt = 1 + (uint8_t)(rand() % 2); break;
    case ET_CREEPER:  drop = 289; cnt = 1 + (uint8_t)(rand() % 2); break;
    default: break;
    }
    if (drop > 0) spawn_dropped_item((int)m->x, (int)m->y, (int)m->z, (uint16_t)drop, cnt);
}

/* 对生物造成伤害 */
static void damage_mob(mob_t *m, float dmg, int attacker_idx)
{
    if (!m->active) return;
    m->health -= dmg;
    broadcast_entity_status(m->entity_id, 2);
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_mob_health_meta(c, m);
    }
    if (m->hostile && attacker_idx >= 0) m->target_idx = attacker_idx;
    if (m->health <= 0) {
        broadcast_entity_status(m->entity_id, 3);
        mob_drop(m);
        destroy_mob(m);
    }
}

/* 按 eid 找生物 */
static mob_t *find_mob_by_eid(int32_t eid)
{
    for (int i = 0; i < MAX_MOBS; i++) if (s_mobs[i].active && s_mobs[i].entity_id == eid) return &s_mobs[i];
    return NULL;
}

/* Player List Item (0x38, action=add) */
static void send_player_list_add(mc_client_t *to, mc_client_t *who)
{
    uint8_t sbuf[64];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x38);
    pb_varint(&b, 0);                   /* action: add */
    pb_varint(&b, 1);                   /* count */
    pb_i64(&b, (int64_t)who->uuid_msb);
    pb_i64(&b, (int64_t)who->uuid_lsb);
    pb_string(&b, who->username);
    pb_varint(&b, 0);                   /* properties */
    pb_varint(&b, GAMEMODE);
    pb_varint(&b, 0);                   /* ping */
    pb_bool(&b, false);                 /* no display name */
    send_packet(to, &b);
}

/* ---------------- 聊天 ---------------- */
static void chat_to(mc_client_t *c, const char *who, const char *msg)
{
    char esc[400], json[900];
    json_escape(who, esc, sizeof(esc));
    snprintf(json, sizeof(json), "{\"text\":\"%s\",\"color\":\"gray\"}", esc);
    send_chat(c, json);

    json_escape(msg, esc, sizeof(esc));
    snprintf(json, sizeof(json), "{\"text\":\"%s\"}", esc);
    send_chat(c, json);
}

static void server_chat(const char *msg)
{
    char esc[400], json[900];
    json_escape(msg, esc, sizeof(esc));
    snprintf(json, sizeof(json), "{\"text\":\"[Server] %s\",\"color\":\"yellow\"}", esc);
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && mc_ws_clients[i].state == CS_MC_PLAY) {
            send_chat(&mc_ws_clients[i], json);
        }
    }
}

void mc_broadcast_chat(const char *text)
{
    server_chat(text);
}

void mc_broadcast_block_change(int x, int y, int z)
{
    uint16_t st = mc_world_get_block(x, y, z);
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && mc_ws_clients[i].state == CS_MC_PLAY) {
            send_block_change(&mc_ws_clients[i], x, y, z, st);
        }
    }
}

/* ---------------- 命令 ---------------- */
static void handle_command(mc_client_t *c, const char *cmd)
{
    if (strcmp(cmd, "/save") == 0) {
        mc_world_store_save();
        save_chests();
        save_inventory(c);
        server_chat("世界/箱子/背包已保存到 SD 卡");
    } else if (strcmp(cmd, "/spawn") == 0) {
        c->pos_x = mc_world_spawn_x() + 0.5;
        c->pos_y = mc_world_spawn_y() + 1.1;
        c->pos_z = mc_world_spawn_z() + 0.5;
        c->yaw = 0; c->pitch = 0;
        send_pos_look(c);
        server_chat("你已回到出生点");
    } else if (strcmp(cmd, "/list") == 0) {
        char buf[128] = "在线玩家:";
        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
            if (mc_ws_clients[i].active && mc_ws_clients[i].state == CS_MC_PLAY) {
                strncat(buf, " ", sizeof(buf) - strlen(buf) - 1);
                strncat(buf, mc_ws_clients[i].username, sizeof(buf) - strlen(buf) - 1);
            }
        }
        server_chat(buf);
    } else if (strcmp(cmd, "/night") == 0) {
        s_world_tick = 18000;                 /* 午夜：方便立刻验证敌对生物 */
        mc_world_set_sky_light(0);
        broadcast_time();
        s_last_spawn_ms = 0;                  /* 下一 tick 立即尝试刷怪 */
        server_chat("已切换到夜晚，敌对生物很快会出现");
    } else if (strcmp(cmd, "/day") == 0) {
        s_world_tick = 6000;
        mc_world_set_sky_light(15);
        broadcast_time();
        server_chat("已切换到白天");
    } else if (strcmp(cmd, "/help") == 0) {
        server_chat("命令: /save /spawn /list /night /day /help");
    } else {
        char buf[80];
        snprintf(buf, sizeof(buf), "未知命令: %s", cmd);
        server_chat(buf);
    }
}

/* 把玩家 c 的位置广播给其他在线玩家 */
static void broadcast_mc_pos(mc_client_t *c)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *o = &mc_ws_clients[i];
        if (o->active && o->state == CS_MC_PLAY && o != c) {
            send_entity_teleport(o, c);
        }
    }
}

/* ---------------- 收包处理 ---------------- */
static void handle_packet(mc_client_t *c, const uint8_t *data, size_t len)
{
    rd_init(data, len);
    int32_t id;
    if (!rd_varint(&id)) return;
    c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;

    switch (id) {
    case 0x00: {                    /* Keep Alive */
        int32_t ka;
        rd_i32(&ka);
        break;
    }
    case 0x01: {                    /* Chat Message */
        char msg[128];
        if (!rd_string(msg, sizeof(msg))) break;
        if (msg[0] == '/') {
            handle_command(c, msg);
        } else {
            for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
                if (mc_ws_clients[i].active && mc_ws_clients[i].state == CS_MC_PLAY) {
                    chat_to(&mc_ws_clients[i], c->username, msg);
                }
            }
        }
        break;
    }
    case 0x02: {                    /* Use Item / Attack Entity：VarInt eid + VarInt action(0=interact,1=attack) */
        int32_t eid, action;
        if (!rd_varint(&eid)) break;
        if (!rd_varint(&action)) break;
        if (action == 1) {          /* attack */
            mob_t *m = find_mob_by_eid(eid);
            if (m) {
                /* 伤害 = 手持武器：剑按材质增强，其余徒手 1，工具 2 */
                int h = c->current_item;
                int16_t held = (h >= 0 && h < 9) ? c->inv_id[h] : 0;
                tool_info_t ti = tool_info(held);
                float dmg = 1.0f;
                if (ti.type == TOOL_SWORD) dmg = 2.0f + ti.tier * 1.0f;  /* 木3 石4 铁5 钻6 */
                else if (ti.type != TOOL_NONE) dmg = 2.0f;
                int attacker = (int)(c - mc_ws_clients);
                damage_mob(m, dmg, attacker);
                ESP_LOGI(TAG, "玩家攻击生物 eid=%d type=%d dmg=%.1f", eid, m->type, dmg);
            }
        } else if (action == 0) {   /* interact：手持小麦繁殖动物 */
            mob_t *m = find_mob_by_eid(eid);
            if (m && !m->hostile) {
                int h = c->current_item;
                int16_t held = (h >= 0 && h < 9) ? c->inv_id[h] : 0;
                if (held == 350 && c->inv_cnt[h] > 0) {   /* 小麦 */
                    /* 找附近同类成年动物 */
                    mob_t *mate = NULL;
                    for (int i = 0; i < MAX_MOBS; i++) {
                        mob_t *o = &s_mobs[i];
                        if (o == m || !o->active || o->type != m->type) continue;
                        double ddx = o->x - m->x, ddz = o->z - m->z;
                        if (ddx*ddx + ddz*ddz < 9.0) { mate = o; break; }
                    }
                    if (mate) {
                        spawn_mob(m->type, m->x + 1.0, m->y, m->z + 1.0);
                        server_chat("§a动物繁殖了！");
                    }
                    /* 消耗小麦 */
                    c->inv_cnt[h]--;
                    if (c->inv_cnt[h] <= 0) { c->inv_id[h] = 0; c->inv_cnt[h] = 0; }
                    send_set_slot(c, 36 + h, c->inv_id[h] > 0 ? c->inv_id[h] : -1, (int8_t)c->inv_cnt[h], 0);
                }
            }
        }
        break;
    }
    case 0x03: {                    /* Player (on ground) */
        rd_bool(&c->on_ground);
        break;
    }
    case 0x04: {                    /* Player Position */
        double x, y, z;
        rd_f64_p(&x); rd_f64_p(&y); rd_f64_p(&z);
        rd_bool(&c->on_ground);
        ESP_LOGI(TAG, "pos (%.1f,%.1f,%.1f) og=%d", x, y, z, (int)c->on_ground);
        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        broadcast_mc_pos(c);
        try_pickup_items(c);
        track_fall(c);
        break;
    }
    case 0x05: {                    /* Player Look */
        float yaw, pitch;
        rd_f32_p(&yaw); rd_f32_p(&pitch);
        rd_bool(&c->on_ground);
        c->yaw = yaw; c->pitch = pitch;
        broadcast_mc_pos(c);
        break;
    }
    case 0x06: {                    /* Player Position And Look */
        double x, y, z;
        float yaw, pitch;
        rd_f64_p(&x); rd_f64_p(&y); rd_f64_p(&z);
        rd_f32_p(&yaw); rd_f32_p(&pitch);
        rd_bool(&c->on_ground);
        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        c->yaw = yaw; c->pitch = pitch;
        broadcast_mc_pos(c);
        try_pickup_items(c);
        track_fall(c);
        break;
    }
    case 0x07: {                    /* Player Digging: EaglercraftX = Status(1B) + PackedPos Long(8B BE) + Face(1B) */
        int8_t status, face; int32_t x, y, z;
        uint64_t packed = 0;
        if (!rd_i8(&status)) break;
        if (r_off + 8 > r_len) break;
        for (int i = 0; i < 8; i++) packed = (packed << 8) | r_ptr[r_off + i];
        r_off += 8;
        rd_i8(&face);               /* EaglercraftX 有 face，兼容缺失情况 */
        x = (int32_t)((packed >> 38) & 0x3FFFFFF);
        y = (int32_t)((packed >> 26) & 0xFFF);
        z = (int32_t)(packed & 0x3FFFFFF);
        if (x & (1 << 25)) x |= ~0x3FFFFFF;   /* 26 位符号扩展 */
        if (z & (1 << 25)) z |= ~0x3FFFFFF;
        ESP_LOGD(TAG, "dig status=%d at (%d,%d,%d) face=%d", status, x, y, z, face);
        if (status == 0) {          /* 开始挖掘：记录目标 */
            c->dig_x = x; c->dig_y = y; c->dig_z = z; c->dig_face = (uint8_t)face;
            c->dig_start_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        } else if (status == 2) {   /* 挖掘完成 */
            uint16_t old_st = mc_world_get_block(x, y, z);
            uint16_t old_id = old_st >> 4;
            float hardness = block_hardness(old_id);
            /* 基岩/水不可挖 */
            if (hardness < 0) break;
            /* 手持工具判定 */
            int h = c->current_item;
            int16_t held_id = (h >= 0 && h < 9) ? c->inv_id[h] : 0;
            tool_info_t tool = tool_info(held_id);
            if (old_id != B_AIR && mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {
                mc_broadcast_block_change(x, y, z);
                /* 床/门是两格结构：挖掉一半必须连带清掉另一半，
                 * 否则客户端 TileEntity 引用不存在的另一半 → onLivingUpdate 空指针崩溃。 */
                if (old_id == 26 || old_id == 64) {
                    int meta = (int)(old_st & 0x0F);
                    int ox = x, oy = y, oz = z;
                    if (old_id == 64) {
                        oy = (meta & 0x08) ? y - 1 : y + 1;   /* 门：上下两半 */
                    } else {
                        /* 床：meta&3 是“床脚→床头”方向(0=+Z 1=-X 2=-Z 3=+X)。
                         * 挖床头时必须反方向找床脚；旧代码方向不反，导致另一半残留，
                         * 客户端床 TileEntity 引用不存在的一半 → 崩溃。 */
                        int d = meta & 0x03;
                        if (meta & 0x08) d = (d + 2) & 0x03;
                        if (d == 0) oz = z + 1;
                        else if (d == 1) ox = x - 1;
                        else if (d == 2) oz = z - 1;
                        else ox = x + 1;
                    }
                    uint16_t other = mc_world_get_block(ox, oy, oz);
                    if ((other >> 4) == old_id) {
                        mc_world_set_block(ox, oy, oz, BLK_STATE(B_AIR, 0));
                        mc_broadcast_block_change(ox, oy, oz);
                    }
                    if (old_id == 26) {
                        spawn_dropped_item(x, y, z, 355, 1);  /* 床掉落 item 355 */
                        /* 有人正睡在这张床上：立即强制起床，避免客户端继续引用已删除的床 */
                        for (int j = 0; j < MC_WS_MAX_CLIENTS; j++) {
                            mc_client_t *o = &mc_ws_clients[j];
                            if (!s_sleeping[j]) continue;
                            if ((s_sleep_bed_x[j] == x && s_sleep_bed_y[j] == y && s_sleep_bed_z[j] == z) ||
                                (s_sleep_bed_x[j] == ox && s_sleep_bed_y[j] == oy && s_sleep_bed_z[j] == oz)) {
                                wake_from_bed(o, j);
                            }
                        }
                    }
                }
                /* 正确工具才掉落 */
                int16_t drop = block_drop_id(old_id, tool);
                if (drop > 0) spawn_dropped_item(x, y, z, (uint16_t)drop, 1);
                /* 工具损耗（挖可损耗方块时） */
                if (tool.type != TOOL_NONE) damage_held_tool(c);
                /* 火把/门破坏只用 Block Change，不再重发整块大包 */
                ESP_LOGI(TAG, "dig done: block=%d tool=%d/t%d drop=%d", old_id, tool.type, tool.tier, drop);
            }
        }
        break;
    }
    case 0x08: {                    /* Player Block Placement: packed(8) + face(1) + heldItem(slot) + cursorXYZ(3) */
        int32_t x, y, z; int8_t dir; uint16_t block_id = 0;
        int total = r_len - r_off;
        if (r_off + 8 <= r_len) {
            uint64_t packed = 0;
            for (int i = 0; i < 8; i++) packed = (packed << 8) | r_ptr[r_off + i];
            r_off += 8;
            rd_i8(&dir);
            /* heldItem: i16 id, if >=0 续读 u8 cnt + i16 dmg + u8 nbt */
            int16_t btmp = 0; int8_t cnt = 0; int16_t dmg = 0; uint8_t nbt = 0;
            if (rd_i16p(&btmp)) { block_id = (uint16_t)btmp; if (btmp >= 0) { rd_i8(&cnt); rd_i16p(&dmg); rd_u8(&nbt); } }
            if (r_off + 3 <= r_len) r_off += 3;      /* cursor X/Y/Z */
            x = (int32_t)((packed >> 38) & 0x3FFFFFF);
            y = (int32_t)((packed >> 26) & 0xFFF);
            z = (int32_t)(packed & 0x3FFFFFF);
            if (x & (1 << 25)) x |= ~0x3FFFFFF;
            if (z & (1 << 25)) z |= ~0x3FFFFFF;
            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            /* 右键方块交互（方块 state = id<<4|meta） */
            {
                uint16_t here = mc_world_get_block(x, y, z);
                int16_t here_id = here >> 4;
                if (here_id == 58) {                 /* 工作台 → 3×3 窗口 */
                    open_workbench(c);
                    break;
                } else if (here_id == 54) {          /* 箱子 → 27 格容器窗口 */
                    open_chest(c, x, y, z);
                    break;
                } else if (here_id == 64) {  /* 木门 → 开关 */
                    /* MC1.8 门上下两半都是 block 64：meta bit3(0x08)=上半, bit2(0x04)=开。
                     * 找到下半（meta 无 0x08），同时翻转上下两半的开位。 */
                    int base_y = (here & 0x0F) & 0x08 ? y - 1 : y;
                    uint16_t lower = mc_world_get_block(x, base_y, z);
                    uint16_t upper = mc_world_get_block(x, base_y + 1, z);
                    if ((lower >> 4) == 64 && (upper >> 4) == 64) {
                        int lmeta = (int)(lower & 0x0F);
                        int umeta = (int)(upper & 0x0F);
                        lmeta ^= 0x04;                 /* 切换开 */
                        umeta = (umeta & 0x08) | (lmeta & 0x07);  /* 上半保持 0x08 并同步朝向/开 */
                        mc_world_set_block(x, base_y, z, BLK_STATE(64, lmeta));
                        mc_world_set_block(x, base_y + 1, z, BLK_STATE(64, umeta));
                        mc_broadcast_block_change(x, base_y, z);
                        mc_broadcast_block_change(x, base_y + 1, z);
                    }
                    break;
                } else if (here_id == 26) {          /* 床 → 跳过夜晚到清晨 */
                    /* 床脚坐标：若点到床头(meta 带 0x08)，按水平朝向退回床脚。
                     * meta&3: 0=+Z 1=-X 2=-Z 3=+X，床头在床脚的朝向方向。 */
                    int fx = x, fz = z;
                    int meta = (int)(here & 0x0F);
                    if (meta & 0x08) {
                        int d = meta & 0x03;
                        if (d == 0) fz = z - 1;
                        else if (d == 1) fx = x + 1;
                        else if (d == 2) fz = z + 1;
                        else fx = x - 1;
                    }
                    int pidx = (int)(c - mc_ws_clients);
                    if (s_sleeping[pidx]) wake_from_bed(c, pidx);
                    s_sleeping[pidx] = true;
                    s_sleep_bed_x[pidx] = fx;
                    s_sleep_bed_y[pidx] = y;
                    s_sleep_bed_z[pidx] = fz;
                    send_use_bed(c, fx, y, fz);      /* 让客户端播放躺下动画（床脚坐标） */
                    /* 时序状态机（不能立刻跳时间！否则客户端还在判定"白天不能睡"就被打断）：
                     *   t+800ms  跳到清晨并广播时间（客户端已进入睡眠）
                     *   t+2600ms 先发 Animation(2) 清 sleeping，再 PosLook 站起来
                     * 仅发 PosLook 无法起床：EaglercraftX 的 emT() 才是 wakeUpPlayer。 */
                    uint32_t now_sleep = xTaskGetTickCount() * portTICK_PERIOD_MS;
                    s_wake_ms[pidx] = now_sleep + 800;    /* 第一阶段：跳夜 */
                    s_wake2_ms[pidx] = now_sleep + 2600;  /* 第二阶段：起身 */
                    server_chat("§a你睡了一觉...");
                    break;
                }
            }
            /* 用服务器背包为准：手里必须有可放置方块 */
            int hidx = c->current_item;                 /* 0-8 热键栏 */
            if (hidx < 0 || hidx >= 9) break;
            uint16_t held = (uint16_t)c->inv_id[hidx];
            uint16_t block = item_to_block(held);
            if (block == 0 || dir < 0 || dir > 5) break;
            {
                int px = x, py = y, pz = z;
                switch (dir) {
                case 0: py--; break;
                case 1: py++; break;
                case 2: pz--; break;
                case 3: pz++; break;
                case 4: px--; break;
                case 5: px++; break;
                }
                if (py >= 0 && py < MC_Y_MAX) {
                    /* 火把(block50) meta 必须按放置面(dir)设置，和客户端本地预测一致：
                     *   dir=0/1(下/上) → meta=1 立柱；dir=2北/3南/4西/5东 → 对应贴墙朝向。
                     * 之前统一 meta=1，玩家瞄准侧面放时客户端预测贴墙(斜)、服务端发立柱，
                     * 两者冲突就表现为"火把斜/闪"。现在服务端跟随放置面，完全一致。
                     * 门上下两半都是 block64，meta|0x08=上半。
                     * 床(block26)占水平相邻两格：meta&3=朝向(0南/1西/2北/3东)，bit3=床头。 */
                    uint8_t place_meta = 0;
                    if (block == 50) {
                        /* 逆向 classes.js FnC() + Fc3() 确认 EaglercraftX(1.8) 火把 meta：
                         *   meta 5=UP(立柱), 1=EAST, 2=WEST, 3=SOUTH, 4=NORTH。
                         * dir: 0=下 1=上 2=北(-Z) 3=南(+Z) 4=西(-X) 5=东(+X)。
                         * 之前把墙面朝向整体反了；地上放置又用 meta=0（非规范值），
                         * 客户端可能解析后不渲染 → 表现为“插地上后消失”。
                         * 现在统一用规范 meta：地上=5，墙面=点击面的实际朝向。 */
                        static const uint8_t torch_meta[6] = { 5, 5, 4, 3, 2, 1 };
                        place_meta = (dir >= 0 && dir <= 5) ? torch_meta[dir] : 5;
                    }
                    int bed_dx = 0, bed_dz = 0;      /* 床头相对床脚的偏移 */
                    if (block == 26) {
                        /* 由玩家 yaw 决定朝向：0=南(+Z) 1=西(-X) 2=北(-Z) 3=东(+X) */
                        float a = c->yaw;
                        while (a < 0) a += 360.0f;
                        while (a >= 360.0f) a -= 360.0f;
                        int dir4;
                        if (a >= 45 && a < 135) dir4 = 3;        /* 东 */
                        else if (a >= 135 && a < 225) dir4 = 2;  /* 北 */
                        else if (a >= 225 && a < 315) dir4 = 1;  /* 西 */
                        else dir4 = 0;                            /* 南 */
                        place_meta = (uint8_t)dir4;
                        if (dir4 == 0) bed_dz = 1;
                        else if (dir4 == 1) bed_dx = -1;
                        else if (dir4 == 2) bed_dz = -1;
                        else bed_dx = 1;
                    }
                    uint16_t st = BLK_STATE(block, place_meta);
                    uint16_t old = mc_world_get_block(px, py, pz);
                    if (old != st && mc_world_set_block(px, py, pz, st)) {
                        mc_broadcast_block_change(px, py, pz);
                        /* 门：上半在 Y+1（block64, meta|0x08）。 */
                        if (block == 64 && py + 1 < MC_Y_MAX) {
                            mc_world_set_block(px, py + 1, pz, BLK_STATE(64, 8));
                            mc_broadcast_block_change(px, py + 1, pz);
                        } else if (block == 26) {
                            /* 床：床头在水平相邻格，meta|0x08。 */
                            int hx = px + bed_dx, hz = pz + bed_dz;
                            if (mc_world_get_block(hx, py, hz) == BLK_STATE(B_AIR, 0)) {
                                mc_world_set_block(hx, py, hz, BLK_STATE(26, place_meta | 0x08));
                                mc_broadcast_block_change(hx, py, hz);
                            }
                        }
                        /* 火把只发 Block Change：服务器没有逐方块光照，
                         * 重发整块大包反而可能让客户端把刚放的火把刷掉/闪退。 */
                        /* 橡树树苗(block6)：登记到生长队列（约 15 秒长成） */
                        if (block == 6) {
                            for (int k = 0; k < MAX_SAPLINGS; k++) {
                                if (!s_saplings[k].used) {
                                    s_saplings[k].used = true;
                                    s_saplings[k].x = px; s_saplings[k].y = py; s_saplings[k].z = pz;
                                    s_saplings[k].plant_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
                                    ESP_LOGI(TAG, "树苗已种下 (%d,%d,%d)", px, py, pz);
                                    break;
                                }
                            }
                        }
                        /* 扣减背包并回发 0x2F */
                        c->inv_cnt[hidx]--;
                        if (c->inv_cnt[hidx] <= 0) {
                            c->inv_id[hidx] = 0;
                            c->inv_cnt[hidx] = 0;
                            send_set_slot(c, 36 + hidx, -1, 0, 0);
                        } else {
                            send_set_slot(c, 36 + hidx, (int16_t)held, (int8_t)c->inv_cnt[hidx], 0);
                        }
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "0x08 包过短 len=%d", total);
        }
        break;
    }
    case 0x09: {                    /* Held Item Change: 0x09 + short slot(0-8) */
        int16_t slot;
        if (rd_i16p(&slot) && slot >= 0 && slot < 9) c->current_item = (int8_t)slot;
        break;
    }
    case 0x0A:                      /* Animation */
    case 0x0D: {                    /* Close Window（客户端） */
        uint8_t wid;
        if (rd_u8(&wid)) {
            if (wid == 0) {
                for (int i = 0; i < 4; i++) {
                    if (c->cg_id[i] > 0) {
                        give_item(c, c->cg_id[i], (int8_t)c->cg_cnt[i]);
                        c->cg_id[i] = 0; c->cg_cnt[i] = 0;
                    }
                }
                c->out_id = 0; c->out_cnt = 0;
                ESP_LOGI(TAG, "玩家 %d 关闭背包，2×2 材料已回收", c->entity_id);
            } else if (wid == 1) {
                close_workbench(c);
                ESP_LOGI(TAG, "玩家 %d 关闭工作台", c->entity_id);
            } else if (wid == 2) {
                close_chest(c);
                ESP_LOGI(TAG, "玩家 %d 关闭箱子", c->entity_id);
            }
        }
        break;
    }
    case 0x0E: {                    /* Click Window：窗口点击 */
        uint8_t wid, button, mode;
        int16_t slot, action, cid;
        int8_t ccnt = 0;
        if (!rd_u8(&wid)) break;
        if (!rd_i16p(&slot)) break;
        if (!rd_u8(&button)) break;
        if (!rd_i16p(&action)) break;
        if (!rd_u8(&mode)) break;
        if (!rd_i16p(&cid)) break;
        if (cid >= 0) { int16_t dmg; uint8_t nbt; rd_i8(&ccnt); rd_i16p(&dmg); rd_u8(&nbt); }
        if (cid > 0 && !valid_item_id(cid)) {
            ESP_LOGW(TAG, "ClickWindow 上报非法物品 id=%d，已忽略", cid);
            cid = -1; ccnt = 0;
        }
        ESP_LOGI(TAG, "click win=%d slot=%d btn=%d act=%d mode=%d held=%d x%d",
                 wid, slot, button, action, mode, cid, ccnt);
        /* 拖拽(mode 5/6)统一在 btn=2 结束时分派，避免逐槽放导致数量乱跳 */
        if (handle_drag(c, wid, slot, button, mode)) {
            /* handled */
        }
        else if (wid == 0) handle_click(c, slot, button, mode, cid, ccnt);
        else if (wid == 1) handle_click_wb(c, slot, button, mode, cid, ccnt);
        else if (wid == 2) handle_click_chest(c, slot, button, mode, cid, ccnt);
        send_confirm_transaction(c, wid, action);
        /* 关键：回发光标物品 SetSlot(-1,-1,cursor)。客户端点击是乐观预测，
         * 若它预测的 hn(光标) 与服务端权威结果不同，只能靠这个包纠正；
         * 缺它就会数量乱跳。逆向依据：classes.js 的 D8Q()/DzS()。 */
        send_cursor_slot(c);
        break;
    }
    case 0x13:                      /* Player Abilities */
    case 0x15:                      /* Client Settings */
    case 0x16:                      /* Client Status */
    case 0x17:                      /* Plugin Message */
    default:
        ESP_LOGW(TAG, "UNHANDLED pkt id=0x%02X len=%d", id, r_len);
        break;
    }
}

/* ---------------- 登录流程 ---------------- */
void mc_proto_enter_login(mc_client_t *c)
{
    /* 同名旧槽清理：浏览器刷新/重连时会创建新 WebSocket（新 fd），
     * 旧槽若仍停留在 CS_MC_PLAY，30 秒后会触发假"退出游戏"广播。
     * 这里在登录时主动静默踢掉同名旧连接。 */
    if (c->username[0]) {
        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
            mc_client_t *o = &mc_ws_clients[i];
            if (o == c || !o->active || o->state != CS_MC_PLAY) continue;
            if (strcmp(o->username, c->username) == 0) {
                ESP_LOGW(TAG, "同名旧连接 %s 被新连接替换，静默清理", o->username);
                mc_ws_close_client(o);
            }
        }
    }

    c->state = CS_MC_LOGIN;
    c->entity_id = s_next_entity++;
    c->pos_x = mc_world_spawn_x() + 0.5;
    c->pos_y = mc_world_spawn_y() + 1.1;
    c->pos_z = mc_world_spawn_z() + 0.5;
    c->yaw = 0; c->pitch = 0;
    c->keepalive_id = 0;
    c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    c->no_rx_since_ms = 0;
    c->last_ka_ms = 0;
    {
        int pidx = (int)(c - mc_ws_clients);
        s_sleeping[pidx] = false;
        s_wake_ms[pidx] = 0;
        s_wake2_ms[pidx] = 0;
    }

    /* 背包初始化 + 新手礼包（保证各功能可立即体验） */
    memset(c->inv_id, 0, sizeof(c->inv_id));
    memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
    c->current_item = 0;
    c->inv_id[0] = 270; c->inv_cnt[0] = 1;    /* 木镐 */
    c->inv_id[1] = 58;  c->inv_cnt[1] = 1;    /* 工作台 */
    c->inv_id[2] = 50;  c->inv_cnt[2] = 16;   /* 火把 */
    c->inv_id[3] = 324; c->inv_cnt[3] = 1;    /* 木门 */
    c->inv_id[4] = 355; c->inv_cnt[4] = 1;    /* 床 */
    c->inv_id[5] = 350; c->inv_cnt[5] = 8;    /* 小麦（繁殖用） */
    c->inv_id[6] = 5;   c->inv_cnt[6] = 16;   /* 木板 */
    /* 若有背包存档则覆盖礼包（存档为空则保留礼包） */
    load_inventory(c);

    /* 合成初始化 */
    memset(c->cg_id, 0, sizeof(c->cg_id));
    memset(c->cg_cnt, 0, sizeof(c->cg_cnt));
    c->out_id = 0; c->out_cnt = 0;

    /* 光标初始化 */
    c->cursor_id = 0; c->cursor_cnt = 0;
    c->wb_open = false;
    c->chest_open = false;
    memset(c->wb_id, 0, sizeof(c->wb_id));
    memset(c->wb_cnt, 0, sizeof(c->wb_cnt));
    c->wb_out_id = 0; c->wb_out_cnt = 0;

    /* 生命 / 饥饿 / 耐久 初始化 */
    c->health = MAX_HEALTH;
    c->hunger = MAX_HUNGER;
    c->saturation = 5.0f;
    c->exhaustion = 0.0f;
    c->air = MAX_AIR;
    c->last_damage_ms = 0;
    c->join_grace_ms = xTaskGetTickCount() * portTICK_PERIOD_MS + 8000;
    c->fall_start_y = c->pos_y;
    c->fall_tracking = false;
    c->in_water = false;
    memset(c->inv_dmg, 0, sizeof(c->inv_dmg));
    c->dig_start_ms = 0;

    send_login_success(c);
    c->state = CS_MC_PLAY;

    send_join_game(c);
    send_spawn_position(c);
    send_time(c);
    send_player_abilities(c);
    send_update_health(c);
    /* 关键：必须在发区块之前先定位客户端。
     * EaglercraftX 在收到 0x08 之前用默认 Y=64，而本世界只有 Y=0~31 的区块，
     * 客户端会在空区里自由落体，浏览器端很容易崩（表现为“进去就闪退”）。 */
    send_pos_look(c);

    /* 出生区域区块：9x9 一次性发完整视野，避免走动时增量累积导致客户端内存耗尽。
     * 每区块分 section0/section1 两个 12.5KB 小包发（已验证稳定的 2 段结构）。 */
    int sx = mc_world_spawn_x() >> 4, sz = mc_world_spawn_z() >> 4;
    ESP_LOGI(TAG, "begin spawn chunks (%d,%d) r=%d (9x9 x 2 sections)", sx, sz, SPAWN_RADIUS);
    for (int dz = -SPAWN_RADIUS; dz <= SPAWN_RADIUS; dz++) {
        for (int dx = -SPAWN_RADIUS; dx <= SPAWN_RADIUS; dx++) {
            /* 发区块期间游戏 tick 仍在跑 KeepAlive 检测，持续刷新活跃时间，
             * 否则登录一结束就被判"无响应"踢下线（进服约 15 秒必掉）。 */
            c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
            c->no_rx_since_ms = 0;
            send_chunk(c, sx + dx, sz + dz, 0x0001);
            vTaskDelay(pdMS_TO_TICKS(15));
            send_chunk(c, sx + dx, sz + dz, 0x0002);
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }
    /* 区块发完后客户端需要时间加载，这里再刷新一次，给足宽限 */
    c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    c->no_rx_since_ms = 0;
    ESP_LOGI(TAG, "spawn chunks done");

    /* 已有玩家实体 + 列表 */
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && &mc_ws_clients[i] != c
            && mc_ws_clients[i].state == CS_MC_PLAY) {
            send_player_list_add(c, &mc_ws_clients[i]);
            send_spawn_player(c, &mc_ws_clients[i]);
        }
    }
    /* 把当前所有掉落物发给新玩家 */
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        if (s_items[i].active) {
            send_spawn_item(c, &s_items[i]);
            send_item_metadata(c, &s_items[i]);
        }
    }
    /* 把当前生物发给新玩家：限制数量，避免登录瞬间大量 SpawnMob 包把浏览器压崩 */
    int replay = 0;
    for (int i = 0; i < MAX_MOBS && replay < 8; i++) {
        if (s_mobs[i].active) { send_spawn_mob(c, &s_mobs[i]); replay++; }
    }

    /* 同步初始背包（热键栏 window slot 36-44） */
    for (int i = 0; i < 9; i++) {
        if (c->inv_id[i] > 0) {
            send_set_slot(c, 36 + i, c->inv_id[i], (int8_t)c->inv_cnt[i], 0);
        }
    }

    /* 区块全部到达后再补一次绝对定位：客户端加载区块时的瞬时下坠会被纠正 */
    c->fall_tracking = false;
    send_pos_look(c);

    /* 通知所有在线玩家有新玩家 */
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && &mc_ws_clients[i] != c
            && mc_ws_clients[i].state == CS_MC_PLAY) {
            send_player_list_add(&mc_ws_clients[i], c);
            send_spawn_player(&mc_ws_clients[i], c);
        }
    }

    char notice[80];
    snprintf(notice, sizeof(notice), "%s 加入了游戏", c->username);
    server_chat(notice);
}

void mc_proto_on_packet(mc_client_t *c, const uint8_t *data, size_t len)
{
    if (!c->active) return;
    if (c->state == CS_MC_PLAY) {
        if (len > 0) ESP_LOGI(TAG, "rx pkt len=%d id=%d", (int)len, data[0]);
        handle_packet(c, data, len);
    }
}

void mc_proto_client_closed(mc_client_t *c)
{
    {
        int pidx = (int)(c - mc_ws_clients);
        s_sleeping[pidx] = false;
        s_wake_ms[pidx] = 0;
        s_wake2_ms[pidx] = 0;
    }
    if (c->state == CS_MC_PLAY) {
        /* 回收打开的容器网格物品，避免丢失 */
        if (c->wb_open) close_workbench(c);
        if (c->chest_open) { c->chest_open = false; }
        if (c->cursor_id > 0) { c->cursor_id = 0; c->cursor_cnt = 0; }
        save_inventory(c);               /* 背包持久化 */
        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
            mc_client_t *o = &mc_ws_clients[i];
            if (o->active && o->state == CS_MC_PLAY && o != c) {
                send_destroy_entities(o, c->entity_id);
            }
        }
        /* 同名去重：若还有同名玩家在线（浏览器重连产生的旧槽），
         * 不广播"退出游戏"，避免活着的玩家看到自己被踢的假提示。 */
        bool same_name_online = false;
        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
            mc_client_t *o = &mc_ws_clients[i];
            if (o != c && o->active && o->state == CS_MC_PLAY &&
                strcmp(o->username, c->username) == 0) {
                same_name_online = true;
                break;
            }
        }
        if (!same_name_online) {
            char notice[80];
            snprintf(notice, sizeof(notice), "%s 退出了游戏", c->username);
            server_chat(notice);
        }
    }
    c->state = CS_CLOSED;
}

/* ---------------- 动态区块加载 ----------------
 * 世界程序生成、理论无限。玩家走动跨区块时，把已加载位图整体平移到新中心，
 * 进入视野的新区块标为未发；随后每 tick 限量的把一个未发区块的 6 个 section
 * 逐个发出。这样进服只需 3x3，走多远都能持续看到地形，且不会因一次性发太多卡死。 */
static void __attribute__((unused)) tick_chunk_stream(mc_client_t *c, uint32_t now_ms)
{
    if (!c->active || c->state != CS_MC_PLAY || !c->tx_buf) return;
    if (now_ms - c->last_stream_ms < (uint32_t)STREAM_PER_TICK * TICK_MS) return;

    const int W = 2 * STREAM_RADIUS + 1;   /* 9 */
    int pcx = (int)floor(c->pos_x) >> 4;
    int pcz = (int)floor(c->pos_z) >> 4;
    int dcx = pcx - c->stream_cx;
    int dcz = pcz - c->stream_cz;

    /* 中心移动超过 1 格：平移位图，重叠部分保留已发标记，新进入的标 0 */
    if (dcx != 0 || dcz != 0) {
        uint8_t nm[81];
        memset(nm, 0, sizeof(nm));
        for (int mz = 0; mz < W; mz++) {
            for (int mx = 0; mx < W; mx++) {
                int ox = mx - dcx, oz = mz - dcz;   /* 旧表中的对应位置 */
                if (ox >= 0 && ox < W && oz >= 0 && oz < W) {
                    nm[mz * W + mx] = c->chunk_map[oz * W + ox];
                }
            }
        }
        memcpy(c->chunk_map, nm, sizeof(nm));
        c->stream_cx = pcx; c->stream_cz = pcz;
        /* 从新进入的边缘开始扫描 */
        c->scan_dz = -STREAM_RADIUS; c->scan_dx = -STREAM_RADIUS;
        ESP_LOGI(TAG, "区块中心移动到 (%d,%d)，开始增量加载", pcx, pcz);
    }

    /* 找下一个未发区块（扫描游标循环一圈） */
    int found = -1;
    for (int n = 0; n < W * W; n++) {
        int idx = c->scan_dz * W + c->scan_dx;
        if (idx >= 0 && idx < W * W && !c->chunk_map[idx]) { found = idx; break; }
        if (++c->scan_dx > STREAM_RADIUS) {
            c->scan_dx = -STREAM_RADIUS;
            if (++c->scan_dz > STREAM_RADIUS) c->scan_dz = -STREAM_RADIUS;
        }
    }
    if (found < 0) return;   /* 视野内已全部加载 */

    int mz = found / W, mx = found % W;
    int wx = c->stream_cx + (mx - STREAM_RADIUS);
    int wz = c->stream_cz + (mz - STREAM_RADIUS);
    for (int s = 0; s < 6; s++) {
        send_chunk(c, wx, wz, (uint16_t)(1u << s));
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    c->chunk_map[found] = 1;
    c->last_rx_ms = now_ms;
    c->no_rx_since_ms = 0;
    /* 游标前进，下次从下一格开始 */
    if (++c->scan_dx > STREAM_RADIUS) {
        c->scan_dx = -STREAM_RADIUS;
        if (++c->scan_dz > STREAM_RADIUS) c->scan_dz = -STREAM_RADIUS;
    }
}

/* 玩家生命 tick：饥饿 / 回血 / 溺水 */
static void tick_vitals(mc_client_t *c, uint32_t now_ms)
{
    /* 头部所在方块（判断水） */
    int hx = (int)floor(c->pos_x);
    int hy = (int)floor(c->pos_y + 1.6);
    int hz = (int)floor(c->pos_z);
    uint16_t head = mc_world_get_block(hx, hy, hz) >> 4;
    bool now_in_water = (head == B_WATER);

    if (now_in_water) {
        if (c->air > 0) {
            c->air--;
        } else {
            /* 溺水：每秒扣 2 心 */
            static uint32_t drown_acc[MC_WS_MAX_CLIENTS];
            int idx = (int)(c - mc_ws_clients);
            drown_acc[idx] += TICK_MS;
            if (drown_acc[idx] >= DROWN_TICK_MS) {
                drown_acc[idx] = 0;
                deal_damage(c, 2.0f, "你溺水了！");
            }
        }
    } else {
        if (c->air < MAX_AIR) c->air += 5;   /* 出水快速回氧 */
        if (c->air > MAX_AIR) c->air = MAX_AIR;
    }
    c->in_water = now_in_water;

    /* 饥饿：每 4s 消耗 0.5 饱食度（简化，不含运动强度） */
    static uint32_t hunger_acc[MC_WS_MAX_CLIENTS];
    static uint32_t heal_acc[MC_WS_MAX_CLIENTS];
    static uint32_t starve_acc[MC_WS_MAX_CLIENTS];
    int idx = (int)(c - mc_ws_clients);
    hunger_acc[idx] += TICK_MS;
    if (hunger_acc[idx] >= HUNGER_TICK_MS) {
        hunger_acc[idx] = 0;
        if (c->saturation > 0) {
            c->saturation -= 0.5f;
        } else if (c->hunger > 0) {
            c->hunger -= 0.5f;
        }
        send_update_health(c);
    }
    /* 饱食度高时自然恢复 */
    if (c->hunger >= 18.0f && c->health < MAX_HEALTH) {
        heal_acc[idx] += TICK_MS;
        if (heal_acc[idx] >= HEAL_TICK_MS) {
            heal_acc[idx] = 0;
            c->health += 1.0f;
            if (c->health > MAX_HEALTH) c->health = MAX_HEALTH;
            send_update_health(c);
        }
    } else {
        heal_acc[idx] = 0;
    }
    /* 饥饿见底扣血 */
    if (c->hunger <= 0.0f) {
        starve_acc[idx] += TICK_MS;
        if (starve_acc[idx] >= STARVE_TICK_MS) {
            starve_acc[idx] = 0;
            deal_damage(c, 1.0f, "你饿得头晕眼花…");
        }
    } else {
        starve_acc[idx] = 0;
    }
}

/* 广播生物位置（用 Entity Teleport 通用版） */
static void mob_teleport_broadcast(const mob_t *m)
{
    uint8_t yaw = (uint8_t)(m->yaw * 256.0f / 360.0f);
    uint8_t pitch = (uint8_t)(m->pitch * 256.0f / 360.0f);
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) {
            send_entity_teleport_eid(c, m->entity_id, m->x, m->y, m->z, yaw, pitch, m->on_ground);
        }
    }
}

/* 生物 AI tick：每 tick 贴地/重力，决策间隔才改变朝向与移动 */
static void tick_mobs(uint32_t now_ms)
{
    bool day = world_is_day();
    const double dt_s = TICK_MS / 1000.0;

    for (int i = 0; i < MAX_MOBS; i++) {
        mob_t *m = &s_mobs[i];
        if (!m->active) continue;

        double old_x = m->x, old_y = m->y, old_z = m->z;

        /* 远离所有玩家才清理；不再按存活时间强制消失 */
        if (nearest_player(m->x, m->y, m->z, 64.0) < 0) {
            destroy_mob(m);
            continue;
        }

        /* 敌对生物白天灼烧（僵尸/骷髅/苦力怕） */
        if (m->hostile && day) {
            static uint32_t burn_acc[MAX_MOBS];
            burn_acc[i] += TICK_MS;
            if (burn_acc[i] >= 2000) {
                burn_acc[i] = 0;
                damage_mob(m, 2.0f, -1);
                if (!m->active) continue;
            }
        }

        /* 贴地与重力：生物脚底始终跟随地形，不再悬空移动 */
        int gy = mob_ground_y(m);
        if (gy >= 0) {
            double target = (double)gy + 0.05;
            if (m->y > target + 0.01) {
                m->vy -= 18.0 * dt_s;
                m->y += m->vy * dt_s;
                if (m->y < target) { m->y = target; m->vy = 0; m->on_ground = true; }
                else m->on_ground = false;
            } else {
                m->y = target; m->vy = 0; m->on_ground = true;
            }
        } else {
            m->vy -= 18.0 * dt_s;
            m->y += m->vy * dt_s;
            m->on_ground = false;
            if (m->y < -8.0) { destroy_mob(m); continue; }
        }

        if (now_ms - m->last_ai_ms < MOB_AI_INTERVAL) {
            if (fabs(m->y - old_y) > 0.01) mob_teleport_broadcast(m);
            continue;
        }
        uint32_t dt = now_ms - m->last_ai_ms;
        if (dt > 1000) dt = 1000;
        m->last_ai_ms = now_ms;
        double speed = m->hostile ? 1.2 : 0.7;      /* 格/秒 */

        int t = nearest_player(m->x, m->y, m->z, 32.0);
        double tx = 0, tz = 0;
        /* 敌对夜晚追击；动物被攻击后(target) 追攻击者 */
        if (m->hostile && !day && t >= 0) {
            tx = mc_ws_clients[t].pos_x; tz = mc_ws_clients[t].pos_z;
        } else if (m->target_idx >= 0 && mc_ws_clients[m->target_idx].active &&
                   mc_ws_clients[m->target_idx].state == CS_MC_PLAY) {
            tx = mc_ws_clients[m->target_idx].pos_x; tz = mc_ws_clients[m->target_idx].pos_z;
        } else {
            /* 随机游走：降低换向频率，避免看起来“乱跑” */
            if ((rand() % 12) == 0) m->yaw = (float)(rand() % 360);
            double rad = m->yaw * 3.14159265 / 180.0;
            tx = m->x + cos(rad) * 4.0;
            tz = m->z + sin(rad) * 4.0;
        }

        double dx = tx - m->x, dz = tz - m->z;
        double dist = sqrt(dx*dx + dz*dz);
        if (dist > 0.3) {
            double step = speed * (dt / 1000.0);
            if (step > dist) step = dist;
            double nx = m->x + dx / dist * step;
            double nz = m->z + dz / dist * step;
            int gx = (int)floor(nx), gz = (int)floor(nz);
            uint16_t blk = mc_world_get_block(gx, (int)floor(m->y), gz) >> 4;
            /* 目标格可通行；允许最多爬 2 格高差（原来 1 格太严，地形起伏时怪会卡住走不过来） */
            int target_ground = surface_y(gx, gz, (int)floor(m->y) + 3);
            if ((blk == B_AIR || blk == B_WATER) && target_ground >= 0 &&
                target_ground <= (int)floor(m->y) + 2) {
                m->x = nx; m->z = nz;
                m->y = (double)target_ground + 0.05;
                m->on_ground = true;
            }
            m->yaw = (float)(atan2(dz, dx) * 180.0 / 3.14159265);
            m->head_yaw = m->yaw;
        }

        /* 敌对攻击玩家 */
        if (m->hostile && t >= 0 && !day) {
            mc_client_t *victim = &mc_ws_clients[t];
            double pdx = victim->pos_x - m->x, pdz = victim->pos_z - m->z;
            double pdy = victim->pos_y - m->y;
            double pdist = sqrt(pdx*pdx + pdz*pdz);
            /* 加垂直距离限制：否则怪在玩家下方几格、水平很近时也会“隔空攻击” */
            if (fabs(pdy) < 1.8 && pdist < MOB_ATTACK_RANGE && now_ms - m->last_attack_ms > 1500) {
                m->last_attack_ms = now_ms;
                if (m->type == ET_CREEPER) {
                    /* 苦力怕自爆：范围 3 格伤害 + 消失 */
                    for (int k = 0; k < MC_WS_MAX_CLIENTS; k++) {
                        mc_client_t *p = &mc_ws_clients[k];
                        if (!p->active || p->state != CS_MC_PLAY) continue;
                        double ddx = p->pos_x - m->x, ddy = p->pos_y - m->y, ddz = p->pos_z - m->z;
                        if (ddx*ddx + ddy*ddy + ddz*ddz < 9.0) deal_damage(p, 6.0f, "苦力怕爆炸了！");
                    }
                    mob_drop(m);
                    destroy_mob(m);
                    continue;
                } else {
                    float dmg = (m->type == ET_ZOMBIE) ? 3.0f : 2.0f;
                    deal_damage(victim, dmg, m->type == ET_SKELETON ? "骷髅射中了你！" : "僵尸攻击了你！");
                }
            }
        }

        if (fabs(m->x - old_x) > 0.001 || fabs(m->y - old_y) > 0.001 ||
            fabs(m->z - old_z) > 0.001) {
            mob_teleport_broadcast(m);
        }
    }
}

/* 刷怪：在玩家周围生成动物（白天）/敌对（夜晚） */
static void try_spawn_mobs(uint32_t now_ms)
{
    if (now_ms - s_last_spawn_ms < 5000) return;    /* 每 5s 尝试一次 */
    s_last_spawn_ms = now_ms;
    bool day = world_is_day();

    /* 找一个在线玩家作为中心 */
    mc_client_t *center = NULL;
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        if (mc_ws_clients[i].active && mc_ws_clients[i].state == CS_MC_PLAY) { center = &mc_ws_clients[i]; break; }
    }
    if (!center) return;

    int types_day[]   = { ET_PIG, ET_SHEEP, ET_COW, ET_CHICKEN };
    int types_night[] = { ET_ZOMBIE, ET_SKELETON, ET_CREEPER };
    int *types = day ? types_day : types_night;
    int n = day ? 4 : 3;

    /* 每次最多刷 2 只，刷怪半径收进已加载区块（客户端只加载出生附近 5×5 区块） */
    for (int k = 0; k < 2; k++) {
        int active_mobs = 0;
        for (int i = 0; i < MAX_MOBS; i++) if (s_mobs[i].active) active_mobs++;
        if (active_mobs >= MAX_MOBS - 2) return;

        int type = types[rand() % n];
        for (int tries = 0; tries < 16; tries++) {
            double ang = (rand() % 360) * 3.14159265 / 180.0;
            double r = 5 + (rand() % 10);            /* 5-14 格 */
            int sx = (int)floor(center->pos_x + cos(ang) * r);
            int sz = (int)floor(center->pos_z + sin(ang) * r);
            int sy = surface_y(sx, sz, 31);
            if (sy > 0 && sy < 31) {
                uint16_t below = mc_world_get_block(sx, sy - 1, sz) >> 4;
                if (below != B_WATER && below != B_LEAVES) {
                    spawn_mob(type, sx + 0.5, sy + 0.05, sz + 0.5);
                    break;
                }
            }
        }
    }
}

/* 树苗生长：约 15 秒后长成橡树（树干 5 格 + 树冠），逐格广播 BlockChange */
static void tick_saplings(uint32_t now_ms)
{
    for (int k = 0; k < MAX_SAPLINGS; k++) {
        sapling_t *sp = &s_saplings[k];
        if (!sp->used || now_ms - sp->plant_ms < 15000) continue;
        /* 树苗还在原地才生长 */
        if ((mc_world_get_block(sp->x, sp->y, sp->z) >> 4) != 6) {
            sp->used = false;
            continue;
        }
        int bx = sp->x, by = sp->y, bz = sp->z;
        /* 清空树苗格，生成树干 y..y+4 */
        for (int dy = 0; dy <= 4; dy++) {
            mc_world_set_block(bx, by + dy, bz, BLK_STATE(B_LOG, 0));
            mc_broadcast_block_change(bx, by + dy, bz);
        }
        /* 树冠：y+3..y+5 的 5×5 范围（切角） */
        for (int dy = 3; dy <= 5; dy++) {
            int r = (dy == 5) ? 1 : 2;
            for (int dz = -r; dz <= r; dz++) {
                for (int dx = -r; dx <= r; dx++) {
                    if (abs(dx) == r && abs(dz) == r && r == 2) continue;  /* 切角 */
                    int xx = bx + dx, zz = bz + dz, yy = by + dy;
                    uint16_t cur = mc_world_get_block(xx, yy, zz);
                    if ((cur >> 4) == B_AIR) {
                        mc_world_set_block(xx, yy, zz, BLK_STATE(B_LEAVES, 0));
                        mc_broadcast_block_change(xx, yy, zz);
                    }
                }
            }
        }
        mc_world_store_save();
        ESP_LOGI(TAG, "树苗长成橡树 (%d,%d,%d)", bx, by, bz);
        sp->used = false;
    }
}

void mc_proto_tick(uint32_t now_ms)
{
    /* 全局：时间推进 + 掉落物物理 + 生物 AI + 过期清理（每个 tick 只做一次） */
    advance_world_time(now_ms, TICK_MS);
    tick_saplings(now_ms);
    step_item_physics(now_ms);
    reap_items(now_ms);
    tick_mobs(now_ms);
    try_spawn_mobs(now_ms);

    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (!c->active) continue;

        if (c->state == CS_MC_PLAY) {
            /* 动态区块加载已停用：固定 9x9 一次性加载，避免客户端累积区块内存耗尽。
             * tick_chunk_stream(c, now_ms); */
            /* 睡床两阶段：先跳夜（客户端已躺下），再发位置包起身 */
            if (s_wake_ms[i] != 0 && now_ms >= s_wake_ms[i]) {
                s_wake_ms[i] = 0;
                s_world_tick = 1000;                 /* 清晨（客户端 time=1000 视为早晨） */
                mc_world_set_sky_light(15);
                broadcast_time();
                server_chat("§a天亮了");
                ESP_LOGI(TAG, "玩家 %s 睡觉跳夜到清晨", c->username);
            }
            if (s_wake2_ms[i] != 0 && now_ms >= s_wake2_ms[i]) {
                wake_from_bed(c, i);   /* Animation(2) 清 sleeping + PosLook 起身 */
                ESP_LOGI(TAG, "玩家 %s 睡醒，已唤醒", c->username);
            }
            if (now_ms - c->last_ka_ms >= KA_INTERVAL_MS) {
                send_keepalive(c);
            }
            /* 掉出世界：安全送回出生点，不再致命扣血（避免加载期穿地导致反复死亡掉线） */
            if (c->pos_y < -5.0) {
                ESP_LOGW(TAG, "玩家 %s 掉出世界，已送回出生点", c->username);
                c->pos_x = mc_world_spawn_x() + 0.5;
                c->pos_y = mc_world_spawn_y() + 1.1;
                c->pos_z = mc_world_spawn_z() + 0.5;
                c->yaw = 0; c->pitch = 0;
                c->fall_tracking = false;
                c->join_grace_ms = now_ms + 3000;
                send_pos_look(c);
                send_update_health(c);
            }
            /* 生命 / 饥饿 / 溺水 */
            tick_vitals(c, now_ms);
            /* keepalive 超时：二次确认，避免把仍在发包/刚重连的活跃连接误判掉。
             * 首次超时只打标记，宽限期内收到任何包就清零；宽限期后仍无响应才断开。 */
            if (now_ms - c->last_rx_ms > KA_TIMEOUT_MS) {
                if (c->no_rx_since_ms == 0) {
                    c->no_rx_since_ms = now_ms;
                    ESP_LOGW(TAG, "玩家 %s 疑似无响应，%d ms 内等待二次确认",
                             c->username, KA_TIMEOUT_GRACE_MS);
                } else if (now_ms - c->no_rx_since_ms >= KA_TIMEOUT_GRACE_MS) {
                    bool dup = false;
                    for (int j = 0; j < MC_WS_MAX_CLIENTS; j++) {
                        mc_client_t *o = &mc_ws_clients[j];
                        if (o != c && o->active && o->state == CS_MC_PLAY &&
                            strcmp(o->username, c->username) == 0) {
                            dup = true;
                            break;
                        }
                    }
                    ESP_LOGW(TAG, "玩家 %s 无响应确认，断开%s",
                             c->username, dup ? "（同名旧槽，静默）" : "");
                    mc_ws_close_client(c);
                    continue;
                }
            } else {
                c->no_rx_since_ms = 0;   /* 收到包，撤销超时计时 */
            }
        }
    }
}

/* ---------------- 背包持久化（按玩家名） ----------------
 * 格式: /sdcard/inv_<name>.txt  每行 "slot,id,cnt,dmg"，slot=0-35。 */
static void save_inventory(mc_client_t *c)
{
    if (!mc_save_ready() || c->username[0] == 0) return;
    char path[80];
    snprintf(path, sizeof(path), "/sdcard/inv_%.12s.txt", c->username);
    FILE *f = fopen(path, "w");
    if (!f) { ESP_LOGW(TAG, "无法写背包存档 %s", path); return; }
    int n = 0;
    for (int i = 0; i < 36; i++) {
        if (c->inv_id[i] > 0 && c->inv_cnt[i] > 0) {
            fprintf(f, "%d,%d,%d,%d\n", i, c->inv_id[i], c->inv_cnt[i], c->inv_dmg[i]);
            n++;
        }
    }
    fprintf(f, "sel,%d\n", c->current_item);
    fclose(f);
    ESP_LOGI(TAG, "背包已保存 %s：%d 件", c->username, n);
}

static void load_inventory(mc_client_t *c)
{
    if (!mc_save_ready() || c->username[0] == 0) return;
    char path[80];
    snprintf(path, sizeof(path), "/sdcard/inv_%.12s.txt", c->username);
    FILE *f = fopen(path, "r");
    if (!f) return;                       /* 无存档：保留新手礼包 */
    /* 先清空礼包，再按存档恢复 */
    memset(c->inv_id, 0, sizeof(c->inv_id));
    memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
    memset(c->inv_dmg, 0, sizeof(c->inv_dmg));
    char line[64];
    int n = 0, dropped = 0;
    while (fgets(line, sizeof(line), f)) {
        int slot, id, cnt, dmg;
        if (sscanf(line, "%d,%d,%d,%d", &slot, &id, &cnt, &dmg) == 4) {
            if (slot >= 0 && slot < 36 && id > 0 && cnt > 0) {
                if (!valid_item_id((int16_t)id)) {
                    /* 旧存档可能含 block 26/64 等无 item 对象的坏 id，必须清掉，
                     * 否则客户端每 tick 调 null.edv() 直接崩溃。 */
                    ESP_LOGW(TAG, "背包存档含非法物品 id=%d slot=%d，已丢弃", id, slot);
                    c->inv_id[slot] = 0; c->inv_cnt[slot] = 0; c->inv_dmg[slot] = 0;
                    dropped++;
                    continue;
                }
                c->inv_id[slot] = (int16_t)id;
                c->inv_cnt[slot] = (uint8_t)(cnt > 64 ? 64 : cnt);
                c->inv_dmg[slot] = (uint16_t)dmg;
                n++;
            }
        } else if (strncmp(line, "sel,", 4) == 0) {
            int sel = atoi(line + 4);
            if (sel >= 0 && sel < 9) c->current_item = (int8_t)sel;
        }
    }
    fclose(f);
    ESP_LOGI(TAG, "背包已加载 %s：%d 件（清理坏物品 %d 件）", c->username, n, dropped);
    if (dropped > 0) save_inventory(c);   /* 回写干净存档，避免每次登录反复清理 */
}

/* ---------------- 箱子持久化 ---------------- */
#define CHEST_SAVE_FILE "/sdcard/chests.txt"

static void save_chests(void)
{
    if (!mc_save_ready()) return;
    FILE *f = fopen(CHEST_SAVE_FILE, "w");
    if (!f) { ESP_LOGW(TAG, "无法写入箱子存档"); return; }
    int n = 0;
    for (int i = 0; i < MAX_CHESTS; i++) {
        chest_t *ch = &s_chests[i];
        if (!ch->used) continue;
        fprintf(f, "%d,%d,%d", ch->x, ch->y, ch->z);
        for (int s = 0; s < 27; s++) {
            if (ch->id[s] > 0) fprintf(f, "|%d.%d.%d", ch->id[s], ch->cnt[s], ch->dmg[s]);
        }
        fputc('\n', f);
        n++;
    }
    fclose(f);
    ESP_LOGI(TAG, "箱子存档完成：%d 个", n);
}

static void load_chests(void)
{
    if (!mc_save_ready()) return;
    FILE *f = fopen(CHEST_SAVE_FILE, "r");
    if (!f) return;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        int x, y, z;
        if (sscanf(line, "%d,%d,%d", &x, &y, &z) != 3) continue;
        chest_t *ch = chest_at(x, y, z, true);
        if (!ch) break;
        char *p = strchr(line, '|');
        while (p) {
            int id, cnt, dmg;
            if (sscanf(p + 1, "%d.%d.%d", &id, &cnt, &dmg) == 3) {
                if (!valid_item_id((int16_t)id)) {
                    ESP_LOGW(TAG, "箱子存档含非法物品 id=%d，已跳过", id);
                    continue;
                }
                for (int s = 0; s < 27; s++) {
                    if (ch->id[s] == 0) { ch->id[s] = (int16_t)id; ch->cnt[s] = (uint8_t)cnt; ch->dmg[s] = (uint16_t)dmg; break; }
                }
            }
            p = strchr(p + 1, '|');
        }
        n++;
    }
    fclose(f);
    ESP_LOGI(TAG, "加载箱子存档：%d 个", n);
}

/* 重置所有玩家背包存档（串口 r 用） */
void mc_proto_reset_inventories(void)
{
    /* 清空在线玩家背包并恢复新手礼包 */
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (!c->active) continue;
        memset(c->inv_id, 0, sizeof(c->inv_id));
        memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
        memset(c->inv_dmg, 0, sizeof(c->inv_dmg));
        c->inv_id[0] = 270; c->inv_cnt[0] = 1;
        c->inv_id[1] = 58;  c->inv_cnt[1] = 1;
        c->inv_id[2] = 50;  c->inv_cnt[2] = 16;
        c->inv_id[3] = 324; c->inv_cnt[3] = 1;
        c->inv_id[4] = 355; c->inv_cnt[4] = 1;
        c->inv_id[5] = 350; c->inv_cnt[5] = 8;
        c->inv_id[6] = 5;   c->inv_cnt[6] = 16;
        c->current_item = 0;
        for (int s = 0; s < 9; s++) {
            send_set_slot(c, 36 + s, c->inv_id[s] > 0 ? c->inv_id[s] : -1,
                          (int8_t)c->inv_cnt[s], 0);
        }
    }
    /* 删除 SD 卡上所有 inv_*.txt */
    DIR *d = opendir("/sdcard");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strncmp(e->d_name, "inv_", 4) == 0) {
                char path[96];
                snprintf(path, sizeof(path), "/sdcard/%.60s", e->d_name);
                remove(path);
            }
        }
        closedir(d);
    }
    ESP_LOGI(TAG, "所有玩家背包已重置");
}

void mc_proto_init(void)
{
    memset(s_chests, 0, sizeof(s_chests));
    load_chests();
    /* 分配实体 ID 从 1 开始（由 enter_login 分配，这里仅记录） */
    ESP_LOGI(TAG, "MC 1.8.8 协议核心已就绪 (协议 %d, 区块半径 %d, 生物/箱子/昼夜已启用)",
             PROTO_VER, SPAWN_RADIUS);
}
