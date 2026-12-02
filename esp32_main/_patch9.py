# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

s = s.replace('#define SPAWN_RADIUS    2               /*',
              '#define SPAWN_RADIUS    1               /*', 1)
s = s.replace('vTaskDelay(pdMS_TO_TICKS(15));',
              'vTaskDelay(pdMS_TO_TICKS(50));', 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
