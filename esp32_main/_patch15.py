# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_world188.c'
s = io.open(p, encoding='utf-8').read()

# 1) serialize_section：13-bit 打包 -> 16-bit 大端
old1 = (
'    pack_blocks_13(blocks, 4096, out);\n'
'    /* block light + sky light：全 0（未光照，客户端自行光照）与全 15 都可，\n'
'       用全 0xF 的 sky light 保持地面全亮，block light 全 0。 */\n'
'    memset(out + 6656, 0x00, 2048);               /* block light */\n'
'    memset(out + 6656 + 2048, 0xFF, 2048);        /* sky light 全亮 */\n'
)
new1 = (
'    /* EaglercraftX：blocks 为 16-bit/block 大端（block state = id<<4|meta），\n'
'       随后 blockLight(2048B) + skyLight(2048B)。 */\n'
'    uint8_t *p = out;\n'
'    for (int i = 0; i < 4096; i++) {\n'
'        uint16_t v = blocks[i];\n'
'        *p++ = (uint8_t)(v >> 8);\n'
'        *p++ = (uint8_t)(v & 0xFF);\n'
'    }\n'
'    memset(out + 8192, 0x00, 2048);               /* block light */\n'
'    memset(out + 8192 + 2048, 0xFF, 2048);        /* sky light 全亮 */\n'
)
assert old1 in s, 'section anchor not found'
s = s.replace(old1, new1, 1)

# 2) serialize_chunk：大小计算
old2 = '            needed += 6656 + 2048 + 2048;\n'
new2 = '            needed += 8192 + 2048 + 2048;\n'
assert old2 in s, 'needed anchor not found'
s = s.replace(old2, new2, 1)

old3 = '            p += 6656 + 2048 + 2048;\n'
new3 = '            p += 8192 + 2048 + 2048;\n'
assert old3 in s, 'p advance anchor not found'
s = s.replace(old3, new3, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
