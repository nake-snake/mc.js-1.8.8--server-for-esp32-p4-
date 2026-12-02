# -*- coding: utf-8 -*-
"""patch20：chunk 序列化值 = state（id<<4|meta），不再 >>4 取纯 id。
   依据：classes.js 4727 行 E$G(HL$, block, id<<4|meta) → 客户端注册表 key 是扩展 id；
   DSC 解码器把网络 16-bit 值直接写入 bfb.data 并以此查 HL$。纯 id 查不到 → 全空气。"""
import io

p = 'main/mc_world188.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """    /* EaglercraftX 格式（classes.js GEb/DSC 实证）：
       blocks = 16-bit/block 小端（低字节在前），值 = 纯 block id（注册表索引）；
       随后 blockLight(2048B) + skyLight(2048B)；biomes 在数据最末。 */
    uint8_t *p = out;
    for (int i = 0; i < 4096; i++) {
        uint16_t v = (uint16_t)(blocks[i] >> 4);   /* state -> 纯 block id */
        *p++ = (uint8_t)(v & 0xFF);                /* 低字节在前 */
        *p++ = (uint8_t)(v >> 8);
    }"""
new = """    /* EaglercraftX 格式（classes.js GEb/DSC + HL$ 注册表实证）：
       blocks = 16-bit/block 小端（低字节在前），值 = state = (block_id<<4 | meta)，
       即客户端 HL$ 注册表的 key（4727 行 E$G(HL$, block, id<<4|meta)）；
       随后 blockLight(2048B) + skyLight(2048B)；biomes 在数据最末。 */
    uint8_t *p = out;
    for (int i = 0; i < 4096; i++) {
        uint16_t v = (uint16_t)blocks[i];          /* state（id<<4|meta）原值 */
        *p++ = (uint8_t)(v & 0xFF);                /* 低字节在前 */
        *p++ = (uint8_t)(v >> 8);
    }"""
assert old in s, 'serialize_section pattern not found'
s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] serialize_section now sends state (id<<4|meta) little-endian')
