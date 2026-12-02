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
'        if (!rd_i8(&face)) break;\n'
'        y = yb;\n'
'        if (status == 2) {          /* 挖掘完成 */\n'
)
new = (
'    case 0x07: {                    /* Player Digging: Status(Byte) X(Int) Y(UByte) Z(Int) Face(Byte) */\n'
'        int8_t status; int32_t x, y, z; int8_t face; uint8_t yb;\n'
'        if (!rd_i8(&status)) break;\n'
'        if (!rd_i32(&x)) break;\n'
'        if (!rd_u8(&yb)) break;\n'
'        if (!rd_i32(&z)) break;\n'
'        if (!rd_i8(&face)) break;\n'
'        y = yb;\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d)", status, x, y, z);\n'
'        if (status == 2) {          /* 挖掘完成 */\n'
)
assert old in s, 'dig anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
