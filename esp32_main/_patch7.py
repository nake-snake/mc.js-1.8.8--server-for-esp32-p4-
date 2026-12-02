# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'/* Entity Metadata (0x1C)：指定 item 持有的方块 */\n'
'static void send_item_metadata(mc_client_t *to, const item_ent_t *it)\n'
'{\n'
'    uint8_t sbuf[24];\n'
'    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));\n'
'    pb_varint(&b, 0x1C);\n'
'    pb_varint(&b, it->entity_id);\n'
'    pb_u8(&b, 1);                       /* index 1 */\n'
'    pb_varint(&b, 2);                   /* type = short */\n'
'    pb_i16(&b, (int16_t)it->block_id);\n'
'    pb_u8(&b, 0x7F);                    /* end */\n'
'    send_packet(to, &b);\n'
'}'
)
new = (
'/* Entity Metadata (0x1C)：指定 item 持有的方块（Slot 类型） */\n'
'static void send_item_metadata(mc_client_t *to, const item_ent_t *it)\n'
'{\n'
'    uint8_t sbuf[32];\n'
'    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));\n'
'    pb_varint(&b, 0x1C);\n'
'    pb_varint(&b, it->entity_id);\n'
'    pb_u8(&b, 1);                       /* index 1 = item slot */\n'
'    pb_varint(&b, 5);                   /* type = Slot */\n'
'    pb_i16(&b, (int16_t)it->block_id);  /* item ID */\n'
'    pb_u8(&b, 1);                       /* count = 1 */\n'
'    pb_i16(&b, 0);                      /* damage = 0 */\n'
'    pb_u8(&b, 0);                       /* no NBT */\n'
'    pb_u8(&b, 0x7F);                    /* end */\n'
'    send_packet(to, &b);\n'
'}'
)
assert old in s, 'item metadata anchor not found'
s = s.replace(old, new, 1)

# 在 spawn_dropped_item 里加日志确认被调用
old2 = (
'    it->active = true;\n'
'    it->entity_id = s_next_item_eid++;\n'
'    it->x = bx + 0.5;\n'
'    it->y = by + 0.25;\n'
'    it->z = bz + 0.5;\n'
'    it->block_id = block_id;\n'
'    it->born_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;\n'
'    broadcast_spawn_item(it);\n'
)
new2 = (
'    it->active = true;\n'
'    it->entity_id = s_next_item_eid++;\n'
'    it->x = bx + 0.5;\n'
'    it->y = by + 0.25;\n'
'    it->z = bz + 0.5;\n'
'    it->block_id = block_id;\n'
'    it->born_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;\n'
'    ESP_LOGI(TAG, "掉落物 spawn eid=%d block=%d at (%d,%d,%d)", it->entity_id, block_id, bx, by, bz);\n'
'    broadcast_spawn_item(it);\n'
)
assert old2 in s, 'spawn log anchor not found'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
