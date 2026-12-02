# -*- coding: utf-8 -*-
"""patch29：地形算法重写
- 确定性 value-noise 起伏地形（高度 2..11），出生区强制平坦(高5)
- 海平面以下填水（静止水 id=9）
- 草地随机生成橡树（树干 B_LOG + 树冠 B_LEAVES，不超 y=15）
- 保持 patch20 chunk 序列化格式不变（16-bit state 小端，section 0）
"""
import io

p = 'main/mc_world188.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """/* 默认地形：超平坦 */
static uint16_t terrain_block(int x, int y, int z)
{
    (void)x; (void)z;
    if (y == 0)       return BLK_STATE(B_BEDROCK, 0);
    if (y == 1 || y == 2) return BLK_STATE(B_DIRT, 0);
    if (y == 3)       return BLK_STATE(B_GRASS, 0);
    return BLK_STATE(B_AIR, 0);
}"""

new = """/* ---------------- 地形：噪声起伏 + 水 + 树 ---------------- */
#define SEA_LEVEL  4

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

/* 地形高度（2..11；出生区 3x3 强制 5 保证出生地面） */
static int terrain_height(int x, int z)
{
    double n = fbm(x, z);              /* 0..1 */
    int h = 2 + (int)(n * 9.0);        /* 2..11 */
    if (x >= SPAWN_X - 3 && x <= SPAWN_X + 3 && z >= SPAWN_Z - 3 && z <= SPAWN_Z + 3) {
        h = 5;
    }
    return h;
}

/* 树的判定：海拔 5..8、避开出生区，确定性哈希 */
static bool tree_here(int x, int z)
{
    int h = terrain_height(x, z);
    if (h < 5 || h > 8) return false;
    if (x >= SPAWN_X - 4 && x <= SPAWN_X + 4 && z >= SPAWN_Z - 4 && z <= SPAWN_Z + 4) return false;
    return vnoise_at(x, z) < 0.05;
}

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
        return BLK_STATE(B_STONE, 0);
    }
    if (y == h) return BLK_STATE(B_GRASS, 0);
    return BLK_STATE(B_AIR, 0);
}"""

assert old in s, 'terrain anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_world188.c: terrain rewritten')
