# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

# 方法表找 readWatchedListFromPacketBuffer / readWatchableObject / writeWatchedList
for m in re.finditer(r'"(E[a-zA-Z0-9_$]+)","(readWatchedListFromPacketBuffer|readWatchableObject|writeWatchedListToPacketBuffer)"', s):
    print('MAP:', m.group(1), '<->', m.group(2))

# 也搜 readItemStackFromBuffer
for m in re.finditer(r'"(E[a-zA-Z0-9_$]+)","(readItemStackFromBuffer|writeItemStackToBuffer)"', s):
    print('MAP2:', m.group(1), '<->', m.group(2))
