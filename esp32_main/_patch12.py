# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

# case 0x04 加坐标日志
old4 = (
'    case 0x04: {                    /* Player Position */\n'
'        double x, y, z;\n'
'        rd_f64_p(&x); rd_f64_p(&y); rd_f64_p(&z);\n'
'        rd_bool(&c->on_ground);\n'
'        c->pos_x = x; c->pos_y = y; c->pos_z = z;\n'
'        broadcast_mc_pos(c);\n'
'        break;\n'
'    }\n'
)
new4 = (
'    case 0x04: {                    /* Player Position */\n'
'        double x, y, z;\n'
'        rd_f64_p(&x); rd_f64_p(&y); rd_f64_p(&z);\n'
'        rd_bool(&c->on_ground);\n'
'        ESP_LOGI(TAG, "pos (%.1f,%.1f,%.1f) og=%d", x, y, z, (int)c->on_ground);\n'
'        c->pos_x = x; c->pos_y = y; c->pos_z = z;\n'
'        broadcast_mc_pos(c);\n'
'        break;\n'
'    }\n'
)
assert old4 in s, 'case 0x04 anchor not found'
s = s.replace(old4, new4, 1)

# case 0x07 加 old_st 日志
old7 = (
'        if (status == 2) {          /* 挖掘完成 */\n'
'            uint16_t old_st = mc_world_get_block(x, y, z);\n'
'            uint16_t old_id = old_st >> 4;\n'
'            if (old_id != B_AIR && mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {\n'
'                mc_broadcast_block_change(x, y, z);\n'
'                spawn_dropped_item(x, y, z, old_id);\n'
'            }\n'
'        }\n'
)
new7 = (
'        if (status == 2) {          /* 挖掘完成 */\n'
'            uint16_t old_st = mc_world_get_block(x, y, z);\n'
'            uint16_t old_id = old_st >> 4;\n'
'            ESP_LOGI(TAG, "dig done: block id=%d at (%d,%d,%d)", old_id, x, y, z);\n'
'            if (old_id != B_AIR && mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {\n'
'                mc_broadcast_block_change(x, y, z);\n'
'                spawn_dropped_item(x, y, z, old_id);\n'
'            }\n'
'        }\n'
)
assert old7 in s, 'case 0x07 old block anchor not found'
s = s.replace(old7, new7, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
