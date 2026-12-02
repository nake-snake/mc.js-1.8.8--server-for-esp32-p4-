# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

# 1) 方法表：handleBlockChange 和 readBlockPos/writeBlockPos
for m in re.finditer(r'"(E[a-zA-Z0-9_$]+)","(handleBlockChange|readBlockPos|writeBlockPos|readVarIntFromBuffer|readItemStackFromBuffer)"', s):
    print('MAP:', m.group(1), '<->', m.group(2))

# 2) 找 readBlockPos 的实现（S23 客户端解包）
m = re.search(r'function EK4\(', s)  # 占位
