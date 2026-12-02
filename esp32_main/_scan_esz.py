# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

m = re.search(r'function ESz\(', s)
if m:
    print('=== ESz impl ===')
    print(s[m.start():m.start()+1800])
