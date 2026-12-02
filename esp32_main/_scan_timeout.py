# -*- coding: utf-8 -*-
import io, re
s = io.open('C:/esp32_test/mcjs_client/1.8.8/classes.js', encoding='utf-8', errors='replace').read()

# 搜索超时相关字符串（连接超时提示）
for kw in ['Connection timed out', 'Timed out', 'timed out', 'connectionTimeout', 'connectTimeout', 'CONNECTION_TIMEOUT', 'timeout', 'ConnectionLost']:
    idxs = [m.start() for m in re.finditer(re.escape(kw), s)]
    if idxs:
        print('===', kw, '->', len(idxs))
        for i in idxs[:4]:
            print('  >>>', repr(s[max(0,i-120):i+160]))
            print('  ---')
