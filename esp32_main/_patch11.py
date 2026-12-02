# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'        if (!rd_i8(&face)) break;\n'
'        y = yb;\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d)", status, x, y, z);\n'
)
new = (
'        rd_i8(&face);  /* EaglercraftX 可能没有 face 字段，越界不 break */\n'
'        y = yb;\n'
'        ESP_LOGI(TAG, "dig status=%d at (%d,%d,%d)", status, x, y, z);\n'
)
assert old in s, 'dig face anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
