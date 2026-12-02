/*
 * mc_world188.h - Minecraft 1.8.8 (协议47) 世界
 *   - 256 高度、超平坦地形（基岩/泥土/草）
 *   - 玩家改动记录 + SD 卡存档（JSON）
 *   - 1.8 Chunk Data 序列化（13-bit block 打包）
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MC_Y_MAX        256
#define MC_CHUNK_BITS   4           /* 16 */
#define MC_CHUNK_SIZE   16
#define MC_SEC_Y        16          /* 每个 section 16 层 */

/* 1.8 常用方块 ID（无 meta） */
enum {
    B_AIR        = 0,
    B_STONE      = 1,
    B_GRASS      = 2,
    B_DIRT       = 3,
    B_COBBLE     = 4,
    B_PLANKS     = 5,
    B_SAPLING    = 6,
    B_BEDROCK    = 7,
    B_WATER      = 9,
    B_SAND       = 12,
    B_GRAVEL     = 13,
    B_LOG        = 17,
    B_LEAVES     = 18,
    B_GLASS      = 20,
    B_TALLGRASS  = 31,
    B_FLOWER_Y   = 37,
    B_FLOWER_R   = 38,
    B_TORCH      = 50,
    B_CHEST      = 54,
    B_FURNACE    = 61,
    B_SNOW       = 78,
    B_SNOWBLOCK  = 80,
    B_OBSIDIAN   = 49,
    B_STONEBRICK = 98,
    B_WOOL       = 35,
    B_IRON_ORE   = 15,
    B_COAL_ORE   = 16,
    B_GOLD_ORE   = 14,
    B_LAPIS_ORE  = 22,
    B_DIAMOND_ORE= 56,
    B_REDSTONE_ORE = 73,
    B_EMERALD_ORE  = 133,
    B_DOOR       = 64,      /* 木门（下方） */
    B_DOOR_UPPER = 65,      /* 木门（上方） */
    B_BED        = 26,      /* 床 */
};

/* 13-bit 状态：id<<4 | meta */
#define BLK_STATE(id, meta) ((uint16_t)(((id) << 4) | (meta)))

/* 地形与方块 */
void mc_world_init(void);
uint16_t mc_world_get_block(int x, int y, int z);
bool mc_world_set_block(int x, int y, int z, uint16_t state);   /* 返回是否有变化 */

/* 昼夜天空光照等级（0-15），由协议层随时间设置，影响 chunk 序列化 */
void mc_world_set_sky_light(uint8_t level);

/* 出生点（块坐标） */
int mc_world_spawn_x(void);
int mc_world_spawn_y(void);
int mc_world_spawn_z(void);

/*
 * 序列化一个 chunk 的 Data 部分（1.8 格式，不含包头）。
 * 输出到 out（容量 cap），返回写入字节数；ground_up / bitmask 同步输出。
 */
/* section_mask: bit0=section0(y0-15), bit1=section1(y16-31)，地表约 y26。
 * 分两次调用可把 25KB 整块拆成两个 12.5KB 小包，避免大帧发送失败。
 * 注意：EaglercraftX 对更多 section 的增量合并有缺陷，勿扩展到 3 段以上。 */
int mc_world_serialize_chunk(int cx, int cz, uint16_t section_mask,
                             uint8_t *out, int cap,
                             bool *ground_up, uint16_t *bitmask);

/* SD 卡存档（依赖 mc_save 已初始化） */
bool mc_world_load_save(void);
void mc_world_store_save(void);
void mc_world_reset(void);          /* 清空地形改动并删除存档 */

#ifdef __cplusplus
}
#endif
