# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'    case 0x07: {                    /* Player Digging: Status(Byte) X(Int) Y(UByte) Z(Int) Face(Byte) */\n'
'        int8_t status; int32_t x, y, z; int8_t face; uint8_t yb;\n'
'        if (!rd_i8(&status)) break;\n'
'        if (!rd_i32(&x)) break;\n'
'        if (!rd_u8(&yb)) break;\n'
'        if (!rd_i32(&z)) break;\n'
'        rd_i8(&face);  /* EaglercraftX 可能没有 face 字段，越界不 break */\n'
'        y = yb;\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d)", status, x, y, z);\n'
)
new = (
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
assert old in s, 'dig anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
