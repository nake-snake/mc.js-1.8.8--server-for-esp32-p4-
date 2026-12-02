# -*- coding: utf-8 -*-
"""patch27：
1) 0x0D Collect Item 字段顺序：1.8 规范 = Collected(物品) 在前, Collector(玩家) 在后
   （此前反了，客户端把玩家当物品、物品当收集者）
2) 新增 0x2F Set Slot：拾取后把物品写进玩家热键栏槽 0（否则客户端物品栏不增加）
3) 0x08 放置：block_id 上限检查（<=196），空手右键(itemId=-1)不再放随机方块
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# ---- 1) 0x0D 顺序 ----
old = """/* Collect Item (0x0D)：广播给所有玩家 */
static void send_collect_item(mc_client_t *collector, int32_t item_eid)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0D);
    pb_varint(&b, collector->entity_id);
    pb_varint(&b, item_eid);
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_packet(c, &b);
    }
}"""
new = """/* Collect Item (0x0D)：1.8 规范 = Collected(物品)在前, Collector(玩家)在后 */
static void send_collect_item(mc_client_t *collector, int32_t item_eid)
{
    uint8_t sbuf[16];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x0D);
    pb_varint(&b, item_eid);              /* collected（物品） */
    pb_varint(&b, collector->entity_id);  /* collector（玩家） */
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_packet(c, &b);
    }
}

/* Set Slot (0x2F)：window=0(玩家背包), slot=热键栏0, Item(Slot 格式) */
static void send_set_slot(mc_client_t *c, int slot, int16_t item_id, int8_t count, int16_t damage)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, 0);                        /* window id = 0（玩家背包） */
    pb_i16(&b, (int16_t)slot);
    pb_i16(&b, item_id);
    pb_u8(&b, (uint8_t)count);
    pb_i16(&b, damage);
    pb_u8(&b, 0);                        /* 无 NBT */
    send_packet(c, &b);
}"""
assert old in s, 'collect item pattern not found'
s = s.replace(old, new, 1)

# ---- 2) 拾取时发 0x2F ----
old = """            int32_t eid = it->entity_id;
            send_collect_item(c, eid);
            broadcast_destroy_entity(eid);
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d", c->entity_id, eid, it->block_id);"""
new = """            int32_t eid = it->entity_id;
            send_collect_item(c, eid);
            broadcast_destroy_entity(eid);
            send_set_slot(c, 0, (int16_t)it->block_id, 1, 0);   /* 进热键栏槽 0 */
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d -> 槽0", c->entity_id, eid, it->block_id);"""
assert old in s, 'pickup pattern not found'
s = s.replace(old, new, 1)

# ---- 3) 0x08 上限检查 ----
old = """            if (block_id > 0 && dir >= 0 && dir <= 5) {"""
new = """            if (block_id > 0 && block_id <= 196 && dir >= 0 && dir <= 5) {"""
assert old in s, 'place pattern not found'
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch27: 0x0D order + 0x2F Set Slot + place id bound')
