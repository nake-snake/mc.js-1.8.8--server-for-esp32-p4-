# -*- coding: utf-8 -*-
"""patch22：0x1C 物品槽 index 1→10（EntityItem DataWatcher index=10），0x0E data 0→1（Item 类型标准值）"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old1 = """    pb_u8(&b, 1);                       /* index 1 = item slot */"""
new1 = """    pb_u8(&b, 10);                      /* index 10 = EntityItem 物品槽 (1.8 DataWatcher) */"""
assert old1 in s, 'index pattern not found'
s = s.replace(old1, new1, 1)

old2 = """    pb_i32(&b, 0);                      /* data = 0 no velocity */
    pb_i16(&b, 0);                      /* speedX */"""
new2 = """    pb_i32(&b, 1);                      /* data = 1 (Item 类型标准值) */
    pb_i16(&b, 0);                      /* speedX */"""
assert old2 in s, 'data pattern not found'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch22: item slot index=10, spawn data=1')
