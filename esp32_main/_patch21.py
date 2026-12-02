# -*- coding: utf-8 -*-
"""patch21：三连修
   1) send_spawn_item 0x0E 补 3 个速度 short（客户端会多读 6 字节，缺失导致 0x1C 错位→显示石头）
   2) case 0x08 放置改 PackedPosition 解包（dig 同款）+ 原始字节 hex 日志
   3) 拾取：位置更新时检测距离，广播 0x0D Collect + 0x13 Destroy
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# ---- 1) 0x0E 补速度字段 ----
old1 = """    pb_i32(&b, 0);                      /* data = 0 no velocity */
    send_packet(to, &b);
}"""
new1 = """    pb_i32(&b, 0);                      /* data = 0 no velocity */
    pb_i16(&b, 0);                      /* speedX */
    pb_i16(&b, 0);                      /* speedY */
    pb_i16(&b, 0);                      /* speedZ */
    send_packet(to, &b);
}"""
assert old1 in s, 'spawn_item pattern not found'
s = s.replace(old1, new1, 1)

# ---- 2) 加拾取函数（0x0D Collect + 0x13 Destroy 广播）----
anchor = """/* 向所有在线玩家广播新掉落物 */"""
pickup_fn = """/* Collect Item (0x0D)：广播给所有玩家 */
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
}

/* 销毁实体并广播 */
static void broadcast_destroy_entity(int32_t eid)
{
    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {
        mc_client_t *c = &mc_ws_clients[i];
        if (c->active && c->state == CS_MC_PLAY) send_destroy_entities(c, eid);
    }
}

/* 玩家位置更新时检测拾取（距离 < 1.5 格） */
static void try_pickup_items(mc_client_t *c)
{
    for (int i = 0; i < MAX_ITEM_ENTS; i++) {
        item_ent_t *it = &s_items[i];
        if (!it->active) continue;
        double dx = c->pos_x - it->x;
        double dy = c->pos_y - it->y;
        double dz = c->pos_z - it->z;
        if (dx * dx + dy * dy + dz * dz < 1.5 * 1.5) {
            int32_t eid = it->entity_id;
            send_collect_item(c, eid);
            broadcast_destroy_entity(eid);
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d", c->entity_id, eid, it->block_id);
        }
    }
}

/* 向所有在线玩家广播新掉落物 */"""
assert anchor in s, 'anchor for pickup not found'
s = s.replace(anchor, pickup_fn, 1)

# ---- 3) 位置更新处调用拾取（0x04 与 0x06）----
old_p4 = """        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        broadcast_mc_pos(c);
        break;
    }
    case 0x05:"""
new_p4 = """        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        broadcast_mc_pos(c);
        try_pickup_items(c);
        break;
    }
    case 0x05:"""
assert old_p4 in s, '0x04 pattern not found'
s = s.replace(old_p4, new_p4, 1)

old_p6 = """        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        c->yaw = yaw; c->pitch = pitch;
        broadcast_mc_pos(c);
        break;
    }"""
new_p6 = """        c->pos_x = x; c->pos_y = y; c->pos_z = z;
        c->yaw = yaw; c->pitch = pitch;
        broadcast_mc_pos(c);
        try_pickup_items(c);
        break;
    }"""
assert old_p6 in s, '0x06 pattern not found'
s = s.replace(old_p6, new_p6, 1)

# ---- 4) 0x08 放置：PackedPosition + hex 日志 ----
old8 = """    case 0x08: {                    /* Player Block Placement: X(Int) Y(UByte) Z(Int) Dir(Byte) Slot CursorX/Y/Z(Byte) */
        int32_t x, y, z; int8_t dir; uint8_t yb;
        if (!rd_i32(&x)) break;
        if (!rd_u8(&yb)) break;
        if (!rd_i32(&z)) break;
        if (!rd_i8(&dir)) break;
        y = yb;
        /* Slot: short blockId, byte count, short damage, NBT */
        int16_t block_id;
        if (!rd_i16p(&block_id)) break;
        if (block_id > 0 && dir >= 0 && dir <= 5) {
            int px = x, py = y, pz = z;
            switch (dir) {
            case 0: py--; break;
            case 1: py++; break;
            case 2: pz--; break;
            case 3: pz++; break;
            case 4: px--; break;
            case 5: px++; break;
            }
            if (py >= 0 && py < MC_Y_MAX) {
                uint16_t st = BLK_STATE((uint16_t)block_id, 0);
                uint16_t old = mc_world_get_block(px, py, pz);
                if (old != st && mc_world_set_block(px, py, pz, st)) {
                    mc_broadcast_block_change(px, py, pz);
                }
            }
        }
        break;
    }"""
new8 = """    case 0x08: {                    /* Player Block Placement: EaglercraftX = PackedPos Long(8B BE) + Dir(1B) + CursorX/Y/Z(3B) + Slot */
        int32_t x, y, z; int8_t dir; uint16_t block_id = 0;
        int total = r_len - r_off;
        if (r_off + 8 <= r_len) {
            uint64_t packed = 0;
            for (int i = 0; i < 8; i++) packed = (packed << 8) | r_ptr[r_off + i];
            r_off += 8;
            rd_i8(&dir);
            if (r_off + 3 <= r_len) r_off += 3;      /* cursor X/Y/Z */
            int16_t btmp = 0; int8_t cnt = 0; int16_t dmg = 0; uint8_t nbt = 0;
            if (rd_i16p(&btmp)) { block_id = (uint16_t)btmp; rd_i8(&cnt); rd_i16p(&dmg); rd_u8(&nbt); }
            x = (int32_t)((packed >> 38) & 0x3FFFFFF);
            y = (int32_t)((packed >> 26) & 0xFFF);
            z = (int32_t)(packed & 0x3FFFFFF);
            if (x & (1 << 25)) x |= ~0x3FFFFFF;
            if (z & (1 << 25)) z |= ~0x3FFFFFF;
            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            if (block_id > 0 && dir >= 0 && dir <= 5) {
                int px = x, py = y, pz = z;
                switch (dir) {
                case 0: py--; break;
                case 1: py++; break;
                case 2: pz--; break;
                case 3: pz++; break;
                case 4: px--; break;
                case 5: px++; break;
                }
                if (py >= 0 && py < MC_Y_MAX) {
                    uint16_t st = BLK_STATE((uint16_t)block_id, 0);
                    uint16_t old = mc_world_get_block(px, py, pz);
                    if (old != st && mc_world_set_block(px, py, pz, st)) {
                        mc_broadcast_block_change(px, py, pz);
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "0x08 包过短 len=%d", total);
        }
        break;
    }"""
assert old8 in s, '0x08 pattern not found'
s = s.replace(old8, new8, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch21 applied: 0x0E speeds, 0x08 packed-pos, pickup logic')
