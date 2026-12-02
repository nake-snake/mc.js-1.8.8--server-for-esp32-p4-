import re
s = open(r'C:\esp32_test\mcjs_client\1.8.8\classes.js', encoding='utf-8', errors='replace').read()

ms = list(re.finditer(r'\.a3\$', s))
print(f'.a3$ hits: {len(ms)}')
for m in ms:
    print(f'@{m.start()}: {s[m.start()-70:m.start()+90]}')
    print()
