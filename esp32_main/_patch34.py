# -*- coding: utf-8 -*-
"""patch34：3×3 工作台合成（完整版）"""
import io

# ============ mc_ws.h ============
p = 'main/mc_ws.h'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    /* 服务器侧光标物品（与客户端光标同步） */
    int16_t cursor_id;
    uint8_t cursor_cnt;
"""
new = """    /* 服务器侧光标物品（与客户端光标同步） */
    int16_t cursor_id;
    uint8_t cursor_cnt;

    /* 工作台窗口（windowId=1，3×3） */
    int16_t wb_id[9];
    uint8_t wb_cnt[9];
    int16_t wb_out_id;
    int8_t  wb_out_cnt;
"""
assert old in s
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws.h: workbench fields added')

# ============ mc_proto.c ============
p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# 1) 在 inv_to_window_slot 注释前插入工作台函数
old = "/* inventory index → 窗口 slot：热键栏(0-8)→36-44，主背包(9-35)→9-35 */"
new = r'''/* 发送 Set Slot（指定窗口 id） */
static void send_set_slot_w(mc_client_t *c, int win_id, int slot, int16_t item_id, int8_t count, int16_t damage)
{
    uint8_t sbuf[32];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2F);
    pb_u8(&b, (uint8_t)win_id);
    pb_i16(&b, (int16_t)slot);
    if (item_id <= 0) { pb_i16(&b, -1); send_packet(c, &b); return; }
    pb_i16(&b, item_id); pb_u8(&b, (uint8_t)count); pb_i16(&b, damage); pb_u8(&b, 0);
    send_packet(c, &b);
}

/* 发送 Open Window（0x2D，EaglercraftX） */
static void send_open_window(mc_client_t *c, uint8_t win_id, uint8_t win_type,
                             const char *title, uint8_t slots)
{
    uint8_t sbuf[128];
    pbuf b; pb_init(&b, sbuf, sizeof(sbuf));
    pb_varint(&b, 0x2D);
    pb_u8(&b, win_id); pb_u8(&b, win_type);
    int tl = (int)strlen(title);
    pb_varint(&b, tl);
    for (int i = 0; i < tl; i++) pb_u8(&b, (uint8_t)title[i]);
    pb_u8(&b, slots);
    send_packet(c, &b);
}

/* 3×3 配方（row-major: 0-2上行, 3-5中行, 6-8下行） */
typedef struct { int16_t in[9]; int16_t out_id; int8_t out_cnt; } recipe3x3_t;
static const recipe3x3_t s_recipes3[] = {
    { { 5,5,5, 0,280,0, 0,280,0 },  270, 1 },  /* 木镐 */
    { { 4,4,4, 0,280,0, 0,280,0 },  274, 1 },  /* 石镐 */
    { { 5,5,0, 5,280,0, 0,280,0 },  271, 1 },  /* 木斧 */
    { { 4,4,0, 4,280,0, 0,280,0 },  275, 1 },  /* 石斧 */
    { { 0,5,0, 0,5,0,   0,280,0 },  268, 1 },  /* 木剑 */
    { { 0,4,0, 0,4,0,   0,280,0 },  272, 1 },  /* 石剑 */
    { { 5,5,5, 5,0,5,   5,5,5 },    54,  1 },  /* 箱子 */
    { { 4,4,4, 4,0,4,   4,4,4 },    61,  1 },  /* 炉子 */
};

static void wb_recalc_output(mc_client_t *c)
{
    int16_t g[9];
    for (int i = 0; i < 9; i++) g[i] = c->wb_id[i];
    int found = -1;
    for (int i = 0; i < (int)(sizeof(s_recipes3)/sizeof(s_recipes3[0])); i++) {
        int ok = 1;
        for (int k = 0; k < 9; k++) if (g[k] != s_recipes3[i].in[k]) { ok = 0; break; }
        if (ok) { found = i; break; }
    }
    if (found >= 0) {
        c->wb_out_id = s_recipes3[found].out_id;
        c->wb_out_cnt = s_recipes3[found].out_cnt;
        send_set_slot_w(c, 1, 0, c->wb_out_id, c->wb_out_cnt, 0);
    } else {
        c->wb_out_id = 0; c->wb_out_cnt = 0;
        send_set_slot_w(c, 1, 0, -1, 0, 0);
    }
}

static void open_workbench(mc_client_t *c)
{
    memset(c->wb_id, 0, sizeof(c->wb_id));
    memset(c->wb_cnt, 0, sizeof(c->wb_cnt));
    c->wb_out_id = 0; c->wb_out_cnt = 0;
    c->cursor_id = 0; c->cursor_cnt = 0;
    send_open_window(c, 1, 1, "container.crafting", 46);
    send_set_slot_w(c, 1, 0, -1, 0, 0);
    for (int i = 0; i < 9; i++) send_set_slot_w(c, 1, 1 + i, -1, 0, 0);
    for (int i = 9; i <= 35; i++) {
        int ws = 10 + (i - 9);
        send_set_slot_w(c, 1, ws, c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], 0);
    }
    for (int i = 0; i < 9; i++) {
        int ws = 37 + i;
        send_set_slot_w(c, 1, ws, c->inv_id[i] > 0 ? c->inv_id[i] : -1, (int8_t)c->inv_cnt[i], 0);
    }
    ESP_LOGI(TAG, "玩家 %d 打开工作台", c->entity_id);
}

static void close_workbench(mc_client_t *c)
{
    for (int i = 0; i < 9; i++) {
        if (c->wb_id[i] > 0) {
            give_item(c, c->wb_id[i], (int8_t)c->wb_cnt[i]);
            c->wb_id[i] = 0; c->wb_cnt[i] = 0;
        }
    }
    if (c->wb_out_id > 0) {
        give_item(c, c->wb_out_id, c->wb_out_cnt);
        c->wb_out_id = 0; c->wb_out_cnt = 0;
    }
}

/* 窗口 1（工作台）点击 */
static void handle_click_wb(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                            int16_t held_id, int8_t held_cnt)
{
    (void)button;
    if (slot < 0 || slot > 45) return;
    if (mode == 1) {
        if (slot == 0 && c->wb_out_id > 0) {
            give_item(c, c->wb_out_id, c->wb_out_cnt);
            for (int i = 0; i < 9; i++) {
                if (c->wb_id[i] > 0) {
                    c->wb_cnt[i]--;
                    if (c->wb_cnt[i] <= 0) { c->wb_id[i] = 0; c->wb_cnt[i] = 0; }
                    send_set_slot_w(c, 1, 1+i, c->wb_id[i] > 0 ? c->wb_id[i] : -1, (int8_t)c->wb_cnt[i], 0);
                }
            }
            c->wb_out_id = 0; c->wb_out_cnt = 0;
            wb_recalc_output(c);
        }
        return;
    }
    if (mode != 0) return;

    /* 输出槽 */
    if (slot == 0) {
        if (held_id > 0 && c->wb_out_id > 0) {
            int16_t oid = c->wb_out_id; int8_t ocnt = c->wb_out_cnt;
            for (int i = 0; i < 9; i++) {
                if (c->wb_id[i] > 0) {
                    c->wb_cnt[i]--;
                    if (c->wb_cnt[i] <= 0) { c->wb_id[i] = 0; c->wb_cnt[i] = 0; }
                    send_set_slot_w(c, 1, 1+i, c->wb_id[i] > 0 ? c->wb_id[i] : -1, (int8_t)c->wb_cnt[i], 0);
                }
            }
            c->wb_out_id = 0; c->wb_out_cnt = 0;
            c->cursor_id = oid; c->cursor_cnt = (uint8_t)ocnt;
            wb_recalc_output(c);
            ESP_LOGI(TAG, "工作台取走 %d×%d", oid, ocnt);
        }
        return;
    }

    /* 网格 slot 1-9 */
    if (slot >= 1 && slot <= 9) {
        int gi = slot - 1;
        if (held_id > 0) {
            c->cursor_id = held_id; c->cursor_cnt = (uint8_t)held_cnt;
            c->wb_id[gi] = 0; c->wb_cnt[gi] = 0;
            send_set_slot_w(c, 1, slot, -1, 0, 0);
            wb_recalc_output(c);
        } else if (c->cursor_id > 0) {
            c->wb_id[gi] = c->cursor_id; c->wb_cnt[gi] = c->cursor_cnt;
            send_set_slot_w(c, 1, slot, c->wb_id[gi], (int8_t)c->wb_cnt[gi], 0);
            c->cursor_id = 0; c->cursor_cnt = 0;
            wb_recalc_output(c);
        }
        return;
    }

    /* 背包 slot 10-45 */
    if (slot >= 10 && slot <= 45) {
        int idx = (slot <= 36) ? (slot - 1) : (slot - 37);
        if (held_id > 0) {
            c->cursor_id = held_id; c->cursor_cnt = (uint8_t)held_cnt;
            c->inv_id[idx] = 0; c->inv_cnt[idx] = 0;
            send_set_slot_w(c, 1, slot, -1, 0, 0);
        } else if (c->cursor_id > 0) {
            c->inv_id[idx] = c->cursor_id; c->inv_cnt[idx] = c->cursor_cnt;
            send_set_slot_w(c, 1, slot, c->inv_id[idx], (int8_t)c->inv_cnt[idx], 0);
            c->cursor_id = 0; c->cursor_cnt = 0;
        }
    }
}

/* inventory index → 窗口 slot：热键栏(0-8)→36-44，主背包(9-35)→9-35 */'''
assert old in s
s = s.replace(old, new, 1)

# 2) 0x08：右键工作台 → 打开窗口
old = """            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            /* 用服务器背包为准：手里必须有可放置方块 */"""
new = """            ESP_LOGI(TAG, "place at (%d,%d,%d) dir=%d block=%d cnt=%d (raw %dB)", x, y, z, dir, block_id, cnt, total);
            /* 右键工作台方块 → 打开 3×3 窗口（不放置） */
            {
                uint16_t here = mc_world_get_block(x, y, z);
                if ((here & 0xFFF) == 58) {
                    open_workbench(c);
                    break;
                }
            }
            /* 用服务器背包为准：手里必须有可放置方块 */"""
assert old in s
s = s.replace(old, new, 1)

# 3) 0x0D Close Window：按 wid 分支
old = """    case 0x0D: {                    /* Close Window（客户端）：合成材料回收 */
        uint8_t wid;
        if (rd_u8(&wid) && wid == 0) {
            for (int i = 0; i < 4; i++) {
                if (c->cg_id[i] > 0) {
                    give_item(c, c->cg_id[i], (int8_t)c->cg_cnt[i]);
                    c->cg_id[i] = 0; c->cg_cnt[i] = 0;
                }
            }
            c->out_id = 0; c->out_cnt = 0;
            ESP_LOGI(TAG, "玩家 %d 关闭窗口，合成材料已回收", c->entity_id);
        }
        break;
    }"""
new = """    case 0x0D: {                    /* Close Window（客户端） */
        uint8_t wid;
        if (rd_u8(&wid)) {
            if (wid == 0) {
                for (int i = 0; i < 4; i++) {
                    if (c->cg_id[i] > 0) {
                        give_item(c, c->cg_id[i], (int8_t)c->cg_cnt[i]);
                        c->cg_id[i] = 0; c->cg_cnt[i] = 0;
                    }
                }
                c->out_id = 0; c->out_cnt = 0;
                ESP_LOGI(TAG, "玩家 %d 关闭背包，2×2 材料已回收", c->entity_id);
            } else if (wid == 1) {
                close_workbench(c);
                ESP_LOGI(TAG, "玩家 %d 关闭工作台", c->entity_id);
            }
        }
        break;
    }"""
assert old in s
s = s.replace(old, new, 1)

# 4) 0x0E Click Window：wid==1 走工作台
old = """        if (wid == 0) handle_click(c, slot, button, mode, cid, ccnt);
        break;"""
new = """        if (wid == 0) handle_click(c, slot, button, mode, cid, ccnt);
        else if (wid == 1) handle_click_wb(c, slot, button, mode, cid, ccnt);
        break;"""
assert old in s
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_proto.c: 3x3 workbench complete')
