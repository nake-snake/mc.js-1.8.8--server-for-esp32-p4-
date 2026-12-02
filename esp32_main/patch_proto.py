# -*- coding: utf-8 -*-
import io, re

p = r'C:\esp32_test\main\mc_proto.c'
with io.open(p, 'r', encoding='utf-8') as f:
    s = f.read()

# 1) 0x07 Player Digging 坐标解析
old07 = '''    case 0x07: {                    /* Player Digging */
        int8_t status; int x, y, z; int8_t face;
        if (!rd_i8(&status)) break;
        if (!rd_position(&x, &y, &z)) break;
        if (!rd_i8(&face)) break;
        if (status == 2) {          /* 挖掘完成 */
            if (mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {
                mc_broadcast_block_change(x, y, z);
            }
        }
        break;
    }'''
new07 = '''    case 0x07: {                    /* Player Digging: Status(Byte) X(Int) Y(UByte) Z(Int) Face(Byte) */
        int8_t status; int x, y, z; int8_t face; uint8_t yb;
        if (!rd_i8(&status)) break;
        if (!rd_i32(&x)) break;
        if (!rd_u8(&yb)) break;
        if (!rd_i32(&z)) break;
        if (!rd_i8(&face)) break;
        y = yb;
        if (status == 2) {          /* 挖掘完成 */
            if (mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {
                mc_broadcast_block_change(x, y, z);
            }
        }
        break;
    }'''
if old07 in s:
    s = s.replace(old07, new07)
    print('patched 0x07')
else:
    print('0x07 pattern NOT found')

# 2) 0x08 Block Placement 坐标解析
old08 = '''    case 0x08: {                    /* Player Block Placement */
        int x, y, z; int8_t dir;
        if (!rd_position(&x, &y, &z)) break;
        if (!rd_i8(&dir)) break;
        /* slot: short blockId, byte count, short damage, NBT(0x00) */
        int16_t block_id;
        if (!rd_i16p(&block_id)) break;
        if (block_id > 0 && dir >= 0 && dir <= 5) {'''
new08 = '''    case 0x08: {                    /* Player Block Placement: X(Int) Y(UByte) Z(Int) Dir(Byte) Slot CursorX/Y/Z(Byte) */
        int x, y, z; int8_t dir; uint8_t yb;
        if (!rd_i32(&x)) break;
        if (!rd_u8(&yb)) break;
        if (!rd_i32(&z)) break;
        if (!rd_i8(&dir)) break;
        y = yb;
        /* Slot: short blockId, byte count, short damage, NBT */
        int16_t block_id;
        if (!rd_i16p(&block_id)) break;
        if (block_id > 0 && dir >= 0 && dir <= 5) {'''
if old08 in s:
    s = s.replace(old08, new08)
    print('patched 0x08')
else:
    print('0x08 pattern NOT found')

# 3) SPAWN_RADIUS 1 -> 2
old_r = '#define SPAWN_RADIUS    1               /* 出生区块半径（(2r+1)^2 个） */'
new_r = '#define SPAWN_RADIUS    2               /* 出生区块半径（(2r+1)^2 个） */'
if old_r in s:
    s = s.replace(old_r, new_r)
    print('patched SPAWN_RADIUS')
else:
    print('SPAWN_RADIUS pattern NOT found')

# 4) 虚空检测：tick 中 pos_y < -5 传送回出生点
old_tick = '''            if (now_ms - c->last_rx_ms > KA_TIMEOUT_MS) {'''
new_tick = '''            /* 掉出世界（区块外虚空）：传送回出生点 */
            if (c->pos_y < -5.0) {
                c->pos_x = mc_world_spawn_x() + 0.5;
                c->pos_y = mc_world_spawn_y() + 0.1;
                c->pos_z = mc_world_spawn_z() + 0.5;
                c->yaw = 0; c->pitch = 0;
                send_pos_look(c);
                send_chat(c, "{\\"text\\":\\"你掉出了世界，已传送回出生点\\",\\"color\\":\\"red\\"}");
            }
            if (now_ms - c->last_rx_ms > KA_TIMEOUT_MS) {'''
if old_tick in s:
    s = s.replace(old_tick, new_tick, 1)
    print('patched void check')
else:
    print('tick pattern NOT found')

with io.open(p, 'w', encoding='utf-8') as f:
    f.write(s)
print('done')
