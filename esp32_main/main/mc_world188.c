/*
 * mc_world188.c - Minecraft 1.8.8 世界
 *
 * 地形：超平坦（y=0 基岩，y=1~2 泥土，y=3 草），出生点在 (8, 4, 8) 附近。
 * 改动记录：玩家改动的方块存入数组（上限 8192），读取时优先查改动表。
 * 区块序列化：每 section 13-bit block (6656B) + block light (2048B) + sky light (2048B)。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"

#include "mc_world188.h"
#include "mc_save.h"

static const char *TAG = "mc_world188";

/* ---------------- 改动记录 ---------------- */
#define MAX_EDITS   8192

typedef struct {
    int16_t x, y, z;        /* 注意 y 用 int16 足够（0..255），x/z 超平坦范围 -32768..32767 */
    uint16_t state;
} edit_t;

static edit_t s_edits[MAX_EDITS];
static int s_edit_count = 0;

/* 昼夜天空光照等级（0=深夜, 15=正午），由协议层设置 */
static uint8_t s_sky_light = 15;
void mc_world_set_sky_light(uint8_t level) { s_sky_light = level > 15 ? 15 : level; }

/* ---------------- 出生点 ---------------- */
#define SPAWN_X  8
#define SPAWN_Z  8
/* 关键：EaglercraftX 客户端对单个 chunk 的增量 section 合并有缺陷。
 * 一旦把地表抬到 section5(y80) 并分 6 个 section 增量发送，会出现
 * “石头飞上天 / 树种在地下”的区块错位，并且第 6 个 section 数据超过
 * 单帧上限引发客户端资源终止退出。
 * 因此回到 y0..31（section0+section1）这一已验证稳定的 2-section 结构。
 * 地表定在 y=26（section1 顶部附近），地下 0..25 共 26 层，是旧版 12 层的两倍多。 */
#define SPAWN_Y  26          /* 出生点所在草方块高度 */

void mc_world_init(void)
{
    s_edit_count = 0;
}

void mc_world_reset(void)
{
    s_edit_count = 0;
    remove("/sdcard/worldsave.json");   /* 删除地形存档 */
    ESP_LOGI(TAG, "地形已重置：改动清空，存档已删除");
}

/* ---------------- 地形：噪声起伏 + 水 + 树 ---------------- */
#define SEA_LEVEL  14         /* 低洼处水位，主地表 14..29 */

/* 确定性格点噪声 [0,1) */
static double vnoise_at(int gx, int gz)
{
    uint32_t h = (uint32_t)(gx * 374761393u + gz * 668265263u);
    h = (h ^ (h >> 13)) * 1274126177u;
    h = h ^ (h >> 16);
    return (double)(h & 0xFFFF) / 65536.0;
}

/* 双线性平滑噪声（格距 2 格） */
static double smooth_noise(int x, int z)
{
    const int NS = 2;
    int gx = (x >= 0 ? x : x - NS + 1) / NS;   /* floor 除法 */
    int gz = (z >= 0 ? z : z - NS + 1) / NS;
    double fx = (double)(x - gx * NS) / NS;
    double fz = (double)(z - gz * NS) / NS;
    double a = vnoise_at(gx, gz), b = vnoise_at(gx + 1, gz);
    double c = vnoise_at(gx, gz + 1), d = vnoise_at(gx + 1, gz + 1);
    double top = a + (b - a) * fx;
    double bot = c + (d - c) * fx;
    return top + (bot - top) * fz;
}

/* 3 倍频叠加：大尺度起伏 + 细节 */
static double fbm(int x, int z)
{
    return 0.55 * smooth_noise(x, z)
         + 0.30 * smooth_noise(x / 2, z / 2)
         + 0.15 * smooth_noise(x / 4, z / 4);
}

/* 地形高度：地表 14..29，地下 0..28 共 26+ 层可挖；树冠最高 h+5=34，
 * 略超 section1(y16..31) 但 EaglercraftX 会在相邻 section 缺失时忽略，
 * 故把树冠上限压到 30 以内。出生区 7x7 强制 h=SPAWN_Y=26，玩家脚底 27.1。 */
static int terrain_height(int x, int z)
{
    double n = fbm(x, z);              /* 0..1 */
    int h = 14 + (int)(n * 15.0);      /* 14..29 */
    if (h > 29) h = 29;
    if (x >= SPAWN_X - 3 && x <= SPAWN_X + 3 && z >= SPAWN_Z - 3 && z <= SPAWN_Z + 3) {
        h = SPAWN_Y;
    }
    return h;
}

/* 树的判定：海拔 16..24、避开出生区；树冠最高 +5=29 不超 section1 */
static bool tree_here(int x, int z)
{
    int h = terrain_height(x, z);
    if (h < 16 || h > 24) return false;
    if (x >= SPAWN_X - 4 && x <= SPAWN_X + 4 && z >= SPAWN_Z - 4 && z <= SPAWN_Z + 4) return false;
    return vnoise_at(x, z) < 0.05;
}

static uint16_t ore_at(int x, int y, int z);   /* 前置声明（分层矿石） */

static uint16_t terrain_block(int x, int y, int z)
{
    int h = terrain_height(x, z);

    /* 树结构：扫描周围 2 格内的树，按相对偏移判定树干/树冠 */
    for (int dz = -2; dz <= 2; dz++) {
        for (int dx = -2; dx <= 2; dx++) {
            int tx = x + dx, tz = z + dz;
            if (!tree_here(tx, tz)) continue;
            int th = terrain_height(tx, tz);
            int relx = -dx, relz = -dz;            /* 相对树的偏移 */
            if (relx == 0 && relz == 0 && y > th && y <= th + 4) {
                return BLK_STATE(B_LOG, 0);        /* 树干 */
            }
            int manh = (relx < 0 ? -relx : relx) + (relz < 0 ? -relz : relz);
            int dy = y - th;
            if (dy >= 3 && dy <= 5 && manh <= 2) {
                if (dy == 5) {
                    if (relx == 0 && relz == 0) return BLK_STATE(B_LEAVES, 0);
                } else if (manh <= 1 || (manh == 2 && (relx == 0 || relz == 0))) {
                    return BLK_STATE(B_LEAVES, 0);
                }
            }
        }
    }

    /* 地形主体 */
    if (y == 0) return BLK_STATE(B_BEDROCK, 0);
    if (h <= SEA_LEVEL) {
        if (y < h) {
            if (y >= h - 2) return BLK_STATE(B_DIRT, 0);
            return BLK_STATE(B_STONE, 0);
        }
        if (y <= SEA_LEVEL) return BLK_STATE(B_WATER, 0);
        return BLK_STATE(B_AIR, 0);
    }
    if (y < h) {
        if (y >= h - 3) return BLK_STATE(B_DIRT, 0);
        return ore_at(x, y, z);        /* 分层矿石 */
    }
    if (y == h) return BLK_STATE(B_GRASS, 0);
    return BLK_STATE(B_AIR, 0);
}

/* 矿石生成（供序列化缓存复用，必须与 terrain_block 一致）
 * 按深度分层：煤/铁全深度；红石深层；金/绿宝石中深层；
 * 青金石深层；钻石最底层。地下 26 层，挖矿仍有纵深。 */
static uint16_t ore_at(int x, int y, int z)
{
    uint32_t oh = (uint32_t)((x * 73856093) ^ (y * 19349663) ^ (z * 83492791));
    oh = (oh ^ (oh >> 13)) * 1274126177u;
    uint32_t r = oh & 0xFFFF;
    if (r < 900)  return BLK_STATE(B_COAL_ORE, 0);       /* 煤 ~5.5% 全深度 */
    if (r < 1080) return BLK_STATE(B_IRON_ORE, 0);       /* 铁 ~1.1% 全深度 */
    if (y <= 12 && r < 1160) return BLK_STATE(B_REDSTONE_ORE, 0); /* 红石 y<=12 */
    if (y <= 10 && r < 1200) return BLK_STATE(B_GOLD_ORE, 0);     /* 金 y<=10 */
    if (y <= 8  && r < 1230) return BLK_STATE(B_LAPIS_ORE, 0);    /* 青金石 y<=8 */
    if (y <= 6  && r < 1250) return BLK_STATE(B_DIAMOND_ORE, 0);  /* 钻石 y<=6 最底 */
    if (y <= 10 && r < 1260) return BLK_STATE(B_EMERALD_ORE, 0);  /* 绿宝石 y<=10 极稀有 */
    return BLK_STATE(B_STONE, 0);
}

uint16_t mc_world_get_block(int x, int y, int z)
{
    if (y < 0 || y >= MC_Y_MAX) {
        return BLK_STATE(B_AIR, 0);
    }
    for (int i = 0; i < s_edit_count; i++) {
        if (s_edits[i].x == x && s_edits[i].y == y && s_edits[i].z == z) {
            return s_edits[i].state;
        }
    }
    return terrain_block(x, y, z);
}

bool mc_world_set_block(int x, int y, int z, uint16_t state)
{
    if (y < 0 || y >= MC_Y_MAX) {
        return false;
    }
    uint16_t old = mc_world_get_block(x, y, z);
    if (old == state) {
        return false;
    }
    for (int i = 0; i < s_edit_count; i++) {
        if (s_edits[i].x == x && s_edits[i].y == y && s_edits[i].z == z) {
            s_edits[i].state = state;
            return true;
        }
    }
    if (s_edit_count < MAX_EDITS) {
        s_edits[s_edit_count].x = (int16_t)x;
        s_edits[s_edit_count].y = (int16_t)y;
        s_edits[s_edit_count].z = (int16_t)z;
        s_edits[s_edit_count].state = state;
        s_edit_count++;
        return true;
    }
    ESP_LOGW(TAG, "改动表已满 (%d)，方块 (%d,%d,%d) 未记录", MAX_EDITS, x, y, z);
    return false;
}

int mc_world_spawn_x(void) { return SPAWN_X; }
int mc_world_spawn_y(void) { return SPAWN_Y; }
int mc_world_spawn_z(void) { return SPAWN_Z; }

/* ---------------- 13-bit 打包 ---------------- */
/* 每 8 个 block 打包为 13 字节（104 位，LSB 优先） */
static void __attribute__((unused)) pack_blocks_13(const uint16_t *blocks, int count, uint8_t *out)
{
    memset(out, 0, (size_t)((count + 7) / 8) * 13);
    for (int i = 0; i < count; i++) {
        uint32_t v = (uint32_t)(blocks[i] & 0x1FFF);
        int bitpos = i * 13;
        int bytepos = bitpos >> 3;
        int shift = bitpos & 7;
        uint32_t packed = v << shift;
        out[bytepos] |= (uint8_t)(packed & 0xFF);
        out[bytepos + 1] |= (uint8_t)((packed >> 8) & 0xFF);
        if (shift > 4) {
            out[bytepos + 2] |= (uint8_t)((packed >> 16) & 0xFF);
        }
    }
}

/* 缓存地形查询（serialize 专用）：hgt/treeh 为 chunk 局部表，仍优先玩家改动 */
static uint16_t block_at_cached(int cx, int cz, int x, int y, int z,
                                const int16_t hgt[MC_CHUNK_SIZE][MC_CHUNK_SIZE],
                                const uint8_t treeh[MC_CHUNK_SIZE][MC_CHUNK_SIZE])
{
    int wx = (cx << 4) + x, wz = (cz << 4) + z;
    for (int i = 0; i < s_edit_count; i++) {
        if (s_edits[i].x == wx && s_edits[i].y == y && s_edits[i].z == wz) {
            return s_edits[i].state;
        }
    }
    int h = hgt[x][z];
    /* 树：查周围 2 格树位置表 */
    for (int dz = -2; dz <= 2; dz++) {
        for (int dx = -2; dx <= 2; dx++) {
            int tx = x + dx, tz = z + dz;
            if (tx < 0 || tx >= MC_CHUNK_SIZE || tz < 0 || tz >= MC_CHUNK_SIZE) continue;
            int th = treeh[tx][tz];
            if (th == 0) continue;
            int relx = -dx, relz = -dz;
            if (relx == 0 && relz == 0 && y > th && y <= th + 4) return BLK_STATE(B_LOG, 0);
            int manh = (relx < 0 ? -relx : relx) + (relz < 0 ? -relz : relz);
            int dy = y - th;
            if (dy >= 3 && dy <= 5 && manh <= 2) {
                if (dy == 5) {
                    if (relx == 0 && relz == 0) return BLK_STATE(B_LEAVES, 0);
                } else if (manh <= 1 || (manh == 2 && (relx == 0 || relz == 0))) {
                    return BLK_STATE(B_LEAVES, 0);
                }
            }
        }
    }
    if (y == 0) return BLK_STATE(B_BEDROCK, 0);
    if (h <= SEA_LEVEL) {
        if (y < h) {
            if (y >= h - 2) return BLK_STATE(B_DIRT, 0);
            return BLK_STATE(B_STONE, 0);
        }
        if (y <= SEA_LEVEL) return BLK_STATE(B_WATER, 0);
        return BLK_STATE(B_AIR, 0);
    }
    if (y < h) {
        if (y >= h - 3) return BLK_STATE(B_DIRT, 0);
        return ore_at(wx, y, wz);
    }
    if (y == h) return BLK_STATE(B_GRASS, 0);
    return BLK_STATE(B_AIR, 0);
}

/* 序列化一个非空 section（yBase = section 底部层） */
static void serialize_section(int cx, int cz, int yBase, uint8_t *out)
{
    /* 先建高度/树位置缓存：每个 (x,z) 只算一次噪声 */
    int16_t hgt[MC_CHUNK_SIZE][MC_CHUNK_SIZE];
    uint8_t treeh[MC_CHUNK_SIZE][MC_CHUNK_SIZE];
    for (int z = 0; z < MC_CHUNK_SIZE; z++) {
        for (int x = 0; x < MC_CHUNK_SIZE; x++) {
            int wx = (cx << 4) + x, wz = (cz << 4) + z;
            hgt[x][z] = (int16_t)terrain_height(wx, wz);
            treeh[x][z] = tree_here(wx, wz) ? (uint8_t)terrain_height(wx, wz) : 0;
        }
    }
    uint16_t blocks[MC_CHUNK_SIZE * MC_CHUNK_SIZE * MC_SEC_Y];
    int idx = 0;
    for (int y = yBase; y < yBase + MC_SEC_Y; y++) {
        for (int z = 0; z < MC_CHUNK_SIZE; z++) {
            for (int x = 0; x < MC_CHUNK_SIZE; x++) {
                blocks[idx++] = block_at_cached(cx, cz, x, y, z, hgt, treeh);
            }
        }
    }
    /* EaglercraftX 格式（classes.js GEb/DSC + HL$ 注册表实证）：
       blocks = 16-bit/block 小端（低字节在前），值 = state = (block_id<<4 | meta)，
       即客户端 HL$ 注册表的 key（4727 行 E$G(HL$, block, id<<4|meta)）；
       随后 blockLight(2048B) + skyLight(2048B)；biomes 在数据最末。 */
    uint8_t *p = out;
    for (int i = 0; i < 4096; i++) {
        uint16_t v = (uint16_t)blocks[i];          /* state（id<<4|meta）原值 */
        *p++ = (uint8_t)(v & 0xFF);                /* 低字节在前 */
        *p++ = (uint8_t)(v >> 8);
    }
    /* ---- 光照 ---- */
    uint8_t *blocklight = out + 8192;
    uint8_t *skylight = out + 8192 + 2048;
    /* 天空光：按当前昼夜等级填充（夜晚变暗，实现视野变化） */
    if (s_sky_light >= 15) {
        memset(skylight, 0xFF, 2048);
    } else {
        for (int i = 0; i < 2048; i++) skylight[i] = (uint8_t)(s_sky_light | (s_sky_light << 4));
    }
    /* 方块光：扫描玩家放置的火把，做半径衰减 */
    memset(blocklight, 0x00, 2048);
    for (int e = 0; e < s_edit_count; e++) {
        if ((s_edits[e].state >> 4) != B_TORCH) continue;
        int tx = s_edits[e].x - (cx << 4);
        int tz = s_edits[e].z - (cz << 4);
        int ty = s_edits[e].y - yBase;
        /* 限定本 section 附近（含跨 section 一格余量） */
        if (tx < -1 || tx > 16 || tz < -1 || tz > 16 || ty < -1 || ty > 16) continue;
        for (int dy = -6; dy <= 6; dy++) {
            for (int dz = -6; dz <= 6; dz++) {
                for (int dx = -6; dx <= 6; dx++) {
                    int lx = tx + dx, ly = ty + dy, lz = tz + dz;
                    if (lx < 0 || lx >= 16 || ly < 0 || ly >= 16 || lz < 0 || lz >= 16) continue;
                    int dist = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) + (dz < 0 ? -dz : dz);
                    if (dist > 14) continue;
                    uint8_t lval = (uint8_t)(15 - dist);
                    if (lval > 1) {
                        int idx = (ly * 16 + lz) * 16 + lx;
                        int byte = idx >> 1;
                        int shift = (idx & 1) << 2;
                        uint8_t cur = (blocklight[byte] >> shift) & 0x0F;
                        if (lval > cur) {
                            blocklight[byte] = (uint8_t)((blocklight[byte] & ~(0x0F << shift)) | (lval << shift));
                        }
                    }
                }
            }
        }
    }
}

/*
 * 序列化 chunk Data 部分。
 * 返回 Data 字节数；出错返回 -1。
 */
int mc_world_serialize_chunk(int cx, int cz, uint16_t section_mask,
                             uint8_t *out, int cap,
                             bool *ground_up, uint16_t *bitmask)
{
    /* 世界覆盖 y=0..31（section0+section1），地表在 y≈26。
     * 调用方分两次调用：先发 section0(groundUp=true)，再发 section1(增量)，
     * 每包约 12.5KB。EaglercraftX 对更多 section 的增量合并有缺陷，
     * 会引发地形错位/资源耗尽，故此处严格限制为 2 段。 */
    uint16_t mask = section_mask & 0x0003;
    if (mask == 0) return -1;

    int needed = 0;
    for (int s = 0; s < 16; s++) {
        if (mask & (1u << s)) {
            needed += 8192 + 2048 + 2048;
        }
    }
    needed += 256;              /* biomes（EaglercraftX：在数据最末，无 block entity count） */

    if (needed > cap) {
        ESP_LOGE(TAG, "chunk 缓冲不足：需要 %d 有 %d", needed, cap);
        return -1;
    }

    uint8_t *p = out;
    for (int s = 0; s < 16; s++) {
        if (mask & (1u << s)) {
            serialize_section(cx, cz, s * MC_SEC_Y, p);
            p += 8192 + 2048 + 2048;
        }
    }
    memset(p, 1, 256);          /* biomes = plains(1)，EaglercraftX 要求在最末 */

    /* 只有包含 section0 的包才是完整地面更新；单独 section1 是增量更新 */
    if (ground_up) *ground_up = (mask & 0x0001) ? true : false;
    if (bitmask)   *bitmask = mask;
    return needed;
}

/* ---------------- SD 卡存档 ---------------- */
#define SAVE_FILE "/sdcard/worldsave.json"

void mc_world_store_save(void)
{
    if (!mc_save_ready()) {
        ESP_LOGW(TAG, "SD 卡未就绪，跳过存档");
        return;
    }
    FILE *f = fopen(SAVE_FILE, "w");
    if (!f) {
        ESP_LOGE(TAG, "无法打开 %s 写入", SAVE_FILE);
        return;
    }
    fputs("{\"spawn\":[" , f);
    fprintf(f, "%d,%d,%d", SPAWN_X, SPAWN_Y, SPAWN_Z);
    fputs("],\"edits\":[", f);
    for (int i = 0; i < s_edit_count; i++) {
        if (i > 0) fputc(',', f);
        fprintf(f, "{\"x\":%d,\"y\":%d,\"z\":%d,\"s\":%u}",
                (int)s_edits[i].x, (int)s_edits[i].y, (int)s_edits[i].z,
                (unsigned)s_edits[i].state);
    }
    fputs("]}", f);
    fclose(f);
    ESP_LOGI(TAG, "存档完成：%d 个改动 → %s", s_edit_count, SAVE_FILE);
}

bool mc_world_load_save(void)
{
    if (!mc_save_ready()) {
        return false;
    }
    struct stat st;
    if (stat(SAVE_FILE, &st) != 0 || st.st_size <= 2) {
        ESP_LOGI(TAG, "无存档，生成新世界");
        return false;
    }
    FILE *f = fopen(SAVE_FILE, "r");
    if (!f) return false;
    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) { fclose(f); return false; }
    size_t rd = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    buf[rd] = '\0';

    mc_world_init();
    const char *p = strstr(buf, "\"edits\":[");
    if (p) {
        p += 9;
        while (s_edit_count < MAX_EDITS) {
            const char *kx = strstr(p, "\"x\":");
            if (!kx) break;
            char *end = NULL;
            long x = strtol(kx + 4, &end, 10);
            const char *ky = strstr(end, "\"y\":");
            if (!ky) break;
            long y = strtol(ky + 4, &end, 10);
            const char *kz = strstr(end, "\"z\":");
            if (!kz) break;
            long z = strtol(kz + 4, &end, 10);
            const char *ks = strstr(end, "\"s\":");
            if (!ks) break;
            long s = strtol(ks + 4, &end, 10);
            s_edits[s_edit_count].x = (int16_t)x;
            s_edits[s_edit_count].y = (int16_t)y;
            s_edits[s_edit_count].z = (int16_t)z;
            s_edits[s_edit_count].state = (uint16_t)s;
            s_edit_count++;
            p = end;
        }
    }
    free(buf);
    ESP_LOGI(TAG, "加载存档成功：%d 个改动", s_edit_count);
    return true;
}
