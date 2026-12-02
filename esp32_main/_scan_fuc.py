# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

for n in ['FuC', 'AOM']:
    m = re.search(r'function ' + re.escape(n) + r'\(', s)
    if m:
        print('=== ' + n + ' impl ===')
        print(s[m.start():m.start()+600])
        print()
    else:
        print(n, 'NOT FOUND')
