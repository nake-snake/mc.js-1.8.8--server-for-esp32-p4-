# -*- coding: utf-8 -*-
"""patch28：背包闭环
- mc_client 增加 36 格背包（热键栏 0-8 + 主背包 9-35）
- 0x2F Set Slot：热键栏 = 窗口 slot 36-44（此前 slot=0 是合成输出格）
- 拾取堆叠（上限 64）/ 找空槽；放置扣减 + 回发 0x2F
- 0x09 Held Item Change 跟踪 current_item
"""
import io

# ============ mc_ws.h ============
p = 'main/mc_ws.h'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    /* 发送缓冲（每连接堆分配，用于大包如 chunk） */
    uint8_t *tx_buf;"""
new = """    /* 背包（index 0-35：0-8 热键栏, 9-35 主背包；id=0 空） */
    int16_t inv_id[36];
    uint8_t inv_cnt[36];
    int8_t current_item;        /* 热键栏选中 0-8 */

    /* 发送缓冲（每连接堆分配，用于大包如 chunk） */
    uint8_t *tx_buf;"""
assert old in s, 'mc_ws.h anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws.h: inv fields added')

# ============ mc_proto.c ============
p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# 1) send_set_slot 支持空槽
old = """static void send_set_slot(mc_client_t *c, int slot, int16_t item_id, int8_t count, int16_t damage)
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
new = """static void send_set_slot(mc_client_t *c, int slot, int16_t item_id, int8_t count, int16_t damage)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, 0);                        /* window id = 0（玩家背包） */
    pb_i16(&b, (int16_t)slot);
    if (item_id <= 0) {
        pb_i16(&b, -1);                  /* 空槽 */
        send_packet(c, &b);
        return;
    }
    pb_i16(&b, item_id);
    pb_u8(&b, (uint8_t)count);
    pb_i16(&b, damage);
    pb_u8(&b, 0);                        /* 无 NBT */
    send_packet(c, &b);
}

/* inventory index → 窗口 slot：热键栏(0-8)→36-44，主背包(9-35)→9-35 */
static int inv_to_window_slot(int idx)
{
    return idx < 9 ? 36 + idx : idx;
}

/* 拾取入包：优先堆叠（上限 64），否则空槽 */
static void give_item(mc_client_t *c, int16_t item_id, int8_t count)
{
    for (int i = 0; i < 36; i++) {
        if (c->inv_id[i] == item_id && c->inv_cnt[i] > 0 && c->inv_cnt[i] < 64) {
            int add = 64 - c->inv_cnt[i];
            if (add > count) add = count;
            c->inv_cnt[i] = (uint8_t)(c->inv_cnt[i] + add);
            count = (int8_t)(count - add);
            send_set_slot(c, inv_to_window_slot(i), item_id, (int8_t)c->inv_cnt[i], 0);
            if (count <= 0) return;
        }
    }
    for (int i = 0; i < 36; i++) {
        if (c->inv_id[i] == 0) {
            c->inv_id[i] = item_id;
            c->inv_cnt[i] = (uint8_t)count;
            send_set_slot(c, inv_to_window_slot(i), item_id, count, 0);
            return;
        }
    }
    ESP_LOGW(TAG, "玩家 %d 背包已满，物品 %d 丢弃", c->entity_id, item_id);
}"""
assert old in s, 'set_slot anchor not found'
s = s.replace(old, new, 1)

# 2) 拾取入包
old = """            send_set_slot(c, 0, (int16_t)it->block_id, 1, 0);   /* 进热键栏槽 0 */
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d -> 槽0", c->entity_id, eid, it->block_id);"""
new = """            give_item(c, (int16_t)it->block_id, 1);
            it->active = false;
            ESP_LOGI(TAG, "玩家 %d 拾取 eid=%d block=%d", c->entity_id, eid, it->block_id);"""
assert old in s, 'pickup anchor not found'
s = s.replace(old, new, 1)

# 3) 0x09 Held Item Change
old = """    case 0x09:                      /* Held Item Change */
    case 0x0A:                      /* Animation */"""
new = """    case 0x09: {                    /* Held Item Change: 0x09 + short slot(0-8) */
        int16_t slot;
        if (rd_i16p(&slot) && slot >= 0 && slot < 9) c->current_item = (int8_t)slot;
        break;
    }
    case 0x0A:                      /* Animation */"""
assert old in s, '0x09 anchor not found'
s = s.replace(old, new, 1)

# 4) 0x08 放置：服务器背包 + 扣减
old = """            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            if (block_id > 0 && block_id <= 196 && dir >= 0 && dir <= 5) {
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
            }"""
new = """            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            /* 用服务器背包为准：手里必须有可放置方块 */
            int hidx = c->current_item;                 /* 0-8 热键栏 */
            uint16_t held = (uint16_t)c->inv_id[hidx];
            if (held <= 0 || held > 196 || dir < 0 || dir > 5) break;
            {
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
                    uint16_t st = BLK_STATE(held, 0);
                    uint16_t old = mc_world_get_block(px, py, pz);
                    if (old != st && mc_world_set_block(px, py, pz, st)) {
                        mc_broadcast_block_change(px, py, pz);
                        /* 扣减背包并回发 0x2F */
                        c->inv_cnt[hidx]--;
                        if (c->inv_cnt[hidx] <= 0) {
                            c->inv_id[hidx] = 0;
                            c->inv_cnt[hidx] = 0;
                            send_set_slot(c, 36 + hidx, -1, 0, 0);
                        } else {
                            send_set_slot(c, 36 + hidx, (int16_t)held, (int8_t)c->inv_cnt[hidx], 0);
                        }
                    }
                }
            }"""
assert old in s, '0x08 anchor not found'
s = s.replace(old, new, 1)

# 5) enter_login 初始化背包
old = """    c->keepalive_id = 0;
    c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    c->last_ka_ms = 0;"""
new = """    c->keepalive_id = 0;
    c->last_rx_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    c->last_ka_ms = 0;

    /* 背包初始化 */
    memset(c->inv_id, 0, sizeof(c->inv_id));
    memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
    c->current_item = 0;"""
assert old in s, 'enter_login anchor not found'
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_proto.c: inventory loop closed')
