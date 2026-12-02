# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'    case 0x07: {                    /* Player Digging */\n'
'        int8_t status; int32_t x, y, z; int8_t face; uint8_t yb;\n'
'        if (!rd_i8(&status)) break;\n'
'        if (!rd_i32(&x)) break;\n'
'        if (!rd_u8(&yb)) break;\n'
'        if (!rd_i32(&z)) break;\n'
'        rd_i8(&face);\n'
'        y = yb;\n'
'        ESP_LOGI(TAG, "dig raw: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",\n'
'            data[1],data[2],data[3],data[4],data[5],data[6],data[7],data[8],data[9],data[10]);\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d)", status, x, y, z);\n'
)
new = (
'    case 0x07: {                    /* Player Digging: EaglercraftX = Status(1B) + PackedPos Long(8B BE) + Face(1B) */\n'
'        int8_t status, face; int32_t x, y, z;\n'
'        uint64_t packed = 0;\n'
'        if (!rd_i8(&status)) break;\n'
'        if (r_off + 8 > r_len) break;\n'
'        for (int i = 0; i < 8; i++) packed = (packed << 8) | r_ptr[r_off + i];\n'
'        r_off += 8;\n'
'        rd_i8(&face);               /* EaglercraftX 有 face，兼容缺失情况 */\n'
'        x = (int32_t)((packed >> 38) & 0x3FFFFFF);\n'
'        y = (int32_t)((packed >> 26) & 0xFFF);\n'
'        z = (int32_t)(packed & 0x3FFFFFF);\n'
'        if (x & (1 << 25)) x |= ~0x3FFFFFF;   /* 26 位符号扩展 */\n'
'        if (z & (1 << 25)) z |= ~0x3FFFFFF;\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d) face=%d", status, x, y, z, face);\n'
)
assert old in s, 'dig anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
