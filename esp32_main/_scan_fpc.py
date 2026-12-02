# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

# FpC 实现
m = re.search(r'function FpC\(', s)
if m:
    print('=== FpC impl ===')
    print(s[m.start():m.start()+600])
print()

# FpC 被调用处（EntityItem 构造）
print('=== FpC call sites ===')
for m in re.finditer(r'FpC\(', s):
    ctx = s[max(0, m.start()-300):m.start()+80]
    print('>>>', repr(ctx))
    print('---')
