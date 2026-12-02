# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_world188.c'
s = io.open(p, encoding='utf-8').read()

# 1) serialize_section：16-bit 小端 + 纯 block id（state = id<<4|meta -> id = state>>4）
old1 = (
'    /* EaglercraftX：blocks 为 16-bit/block 大端（block state = id<<4|meta），\n'
'       随后 blockLight(2048B) + skyLight(2048B)。 */\n'
'    uint8_t *p = out;\n'
'    for (int i = 0; i < 4096; i++) {\n'
'        uint16_t v = blocks[i];\n'
'        *p++ = (uint8_t)(v >> 8);\n'
'        *p++ = (uint8_t)(v & 0xFF);\n'
'    }\n'
)
new1 = (
'    /* EaglercraftX 格式（classes.js GEb/DSC 实证）：\n'
'       blocks = 16-bit/block 小端（低字节在前），值 = 纯 block id（注册表索引）；\n'
'       随后 blockLight(2048B) + skyLight(2048B)；biomes 在数据最末。 */\n'
'    uint8_t *p = out;\n'
'    for (int i = 0; i < 4096; i++) {\n'
'        uint16_t v = (uint16_t)(blocks[i] >> 4);   /* state -> 纯 block id */\n'
'        *p++ = (uint8_t)(v & 0xFF);                /* 低字节在前 */\n'
'        *p++ = (uint8_t)(v >> 8);\n'
'    }\n'
)
assert old1 in s, 'section anchor not found'
s = s.replace(old1, new1, 1)

# 2) serialize_chunk：去掉前置 biomes，去掉 blockEntityCount，biomes 移到最后
old2 = (
'    needed += 256;              /* biomes */\n'
'    needed += 1;                /* block entity count = 0 (VarInt 0x00) */\n'
)
new2 = (
'    needed += 256;              /* biomes（EaglercraftX：在数据最末，无 block entity count） */\n'
)
assert old2 in s, 'needed anchor not found'
s = s.replace(old2, new2, 1)

old3 = (
'    uint8_t *p = out;\n'
'    /* 1.8 格式：ground_up 时 biomes 必须在数据最前，然后才是各 section */\n'
'    memset(p, 1, 256);          /* biome = plains(1) */\n'
'    p += 256;\n'
'    for (int s = 0; s < 16; s++) {\n'
'        if (mask & (1u << s)) {\n'
'            serialize_section(cx, cz, s * MC_SEC_Y, p);\n'
'            p += 8192 + 2048 + 2048;\n'
'        }\n'
'    }\n'
'    *p++ = 0x00;                /* block entity count = 0 */\n'
)
new3 = (
'    uint8_t *p = out;\n'
'    for (int s = 0; s < 16; s++) {\n'
'        if (mask & (1u << s)) {\n'
'            serialize_section(cx, cz, s * MC_SEC_Y, p);\n'
'            p += 8192 + 2048 + 2048;\n'
'        }\n'
'    }\n'
'    memset(p, 1, 256);          /* biomes = plains(1)，EaglercraftX 要求在最末 */\n'
)
assert old3 in s, 'layout anchor not found'
s = s.replace(old3, new3, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
