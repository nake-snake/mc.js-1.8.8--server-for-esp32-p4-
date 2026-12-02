# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

m = re.search(r'function Esp\(', s)
if m:
    print('=== Esp (readBlockPos) impl ===')
    print(s[m.start():m.start()+700])
