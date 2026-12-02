# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

# 1) EntityItem 方法表
print('=== EntityItem method map ===')
for m in re.finditer(r'"(E[a-zA-Z0-9_$]+)","(EntityItem[^"]*)"', s):
    print(m.group(1), '<->', m.group(2))

# 2) DataWatcher 注册函数 addObjectByDataType 调用
print('=== addObjectByDataType ===')
idxs = [m.start() for m in re.finditer('addObjectByDataType', s)]
print('count:', len(idxs))
for i in idxs[:6]:
    print('>>>', repr(s[max(0,i-150):i+150]))
    print('---')

# 3) 找 EntityItem 构造函数（Java 名表）
print('=== "EntityItem" map entries ===')
for m in re.finditer(r'"(E[a-zA-Z0-9_$]+)","[^"]*EntityItem"', s):
    print(m.group(1), '<->', m.group(0)[-30:])
