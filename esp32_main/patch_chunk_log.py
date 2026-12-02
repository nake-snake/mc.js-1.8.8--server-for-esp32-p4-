# -*- coding: utf-8 -*-
import io

p = r'C:\esp32_test\main\mc_proto.c'
with io.open(p, 'r', encoding='utf-8') as f:
    lines = f.readlines()

target = None
for i, l in enumerate(lines):
    if 'mc_world_spawn_x() >> 4' in l:
        target = i
        break
if target is None:
    print('NOT FOUND')
    raise SystemExit(1)

start = target
end = target + 1
braces = 0
while end < len(lines):
    braces += lines[end].count('{') - lines[end].count('}')
    end += 1
    if braces <= 0:
        break

new_block = [
    '    int sx = mc_world_spawn_x() >> 4, sz = mc_world_spawn_z() >> 4;\n',
    '    ESP_LOGI(TAG, "begin spawn chunks (%d,%d) r=%d", sx, sz, SPAWN_RADIUS);\n',
    '    for (int dz = -SPAWN_RADIUS; dz <= SPAWN_RADIUS; dz++) {\n',
    '        for (int dx = -SPAWN_RADIUS; dx <= SPAWN_RADIUS; dx++) {\n',
    '            send_chunk(c, sx + dx, sz + dz);\n',
    '            vTaskDelay(pdMS_TO_TICKS(15));\n',
    '        }\n',
    '    }\n',
    '    ESP_LOGI(TAG, "spawn chunks done");\n',
]
lines[start:end] = new_block

with io.open(p, 'w', encoding='utf-8') as f:
    f.writelines(lines)
print('patched lines', start, '->', end)
