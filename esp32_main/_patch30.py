# -*- coding: utf-8 -*-
"""patch30：地形生成性能优化（修复 patch29 导致登录卡死/超时）
- serialize_section 先构建 16x16 高度表 + 树位置表（每 (x,z) 只算一次噪声）
- block_at_cached 纯查表生成方块（仍优先查玩家改动表）
- 原 terrain_block（树+地形）保留给 get_block 玩家操作时用
"""
import io

p = 'main/mc_world188.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """/* 序列化一个非空 section（yBase = section 底部层） */
static void serialize_section(int cx, int cz, int yBase, uint8_t *out)
{
    uint16_t blocks[MC_CHUNK_SIZE * MC_CHUNK_SIZE * MC_SEC_Y];
    int idx = 0;
    for (int y = yBase; y < yBase + MC_SEC_Y; y++) {
        for (int z = 0; z < MC_CHUNK_SIZE; z++) {
            for (int x = 0; x < MC_CHUNK_SIZE; x++) {
                blocks[idx++] = mc_world_get_block((cx << 4) + x, y, (cz << 4) + z);
            }
        }
    }"""

new = """/* 缓存地形查询（serialize 专用）：hgt/treeh 为 chunk 局部表，仍优先玩家改动 */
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
        return BLK_STATE(B_STONE, 0);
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
    }"""

assert old in s, 'serialize anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_world188.c: serialize cached (fast terrain)')
