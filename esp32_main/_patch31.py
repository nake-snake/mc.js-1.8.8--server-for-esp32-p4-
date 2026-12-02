# -*- coding: utf-8 -*-
"""patch31：随身 2×2 合成系统（背包 UI 自带合成格）
- 配方：原木→木板、木板→木棍、木板2×2→工作台、煤+木棍→火把（含旋转匹配）
- 0x0E Click Window 解析（wiki.vg 1.8：win u8 + slot i16 + btn u8 + action i16 + mode u8 + Slot）
- 合成输出重算：网格变化→匹配→0x2F 更新 slot 0
- 点输出：扣材料/清网格/重算；shift 点输出：结果直接进背包
- 0x0D Close Window：合成材料回收进背包
"""
import io

# ============ mc_ws.h ============
p = 'main/mc_ws.h'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    /* 背包（index 0-35：0-8 热键栏, 9-35 主背包；id=0 空） */
    int16_t inv_id[36];
    uint8_t inv_cnt[36];
    int8_t current_item;        /* 热键栏选中 0-8 */
"""
new = """    /* 背包（index 0-35：0-8 热键栏, 9-35 主背包；id=0 空） */
    int16_t inv_id[36];
    uint8_t inv_cnt[36];
    int8_t current_item;        /* 热键栏选中 0-8 */

    /* 随身 2×2 合成（窗口 slot 1-4 = 网格，slot 0 = 输出） */
    int16_t cg_id[4];
    uint8_t cg_cnt[4];
    int16_t out_id;
    int8_t out_cnt;
"""
assert old in s, 'mc_ws.h anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws.h: crafting fields added')

# ============ mc_proto.c ============
p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# 1) 合成核心函数（插在 give_item 后）
old = """    ESP_LOGW(TAG, "玩家 %d 背包已满，物品 %d 丢弃", c->entity_id, item_id);
}
"""
new = """    ESP_LOGW(TAG, "玩家 %d 背包已满，物品 %d 丢弃", c->entity_id, item_id);
}

/* ---------------- 随身 2×2 合成 ---------------- */
/* 配方（左上0 右上1 左下2 右下3；in 每格 1 个，0=空） */
typedef struct {
    int16_t in[4];
    int16_t out_id;
    int8_t  out_cnt;
} recipe_t;

static const recipe_t s_recipes[] = {
    { { 17,  0, 0,  0  }, 5,   4 },   /* 原木→木板×4 */
    { { 5,   0, 5,  0  }, 280, 4 },   /* 木板竖→木棍×4 */
    { { 5,   5, 5,  5  }, 58,  1 },   /* 木板2×2→工作台 */
    { { 263, 0, 280, 0 }, 50,  4 },   /* 煤+木棍→火把×4 */
};

/* 窗口槽读取/写入（窗口 0 玩家背包） */
static void slot_get(mc_client_t *c, int slot, int16_t *id, uint8_t *cnt)
{
    if (slot == 0) { *id = c->out_id; *cnt = (uint8_t)c->out_cnt; }
    else if (slot >= 1 && slot <= 4) { *id = c->cg_id[slot - 1]; *cnt = c->cg_cnt[slot - 1]; }
    else if (slot >= 9 && slot <= 44) {
        int idx = (slot <= 35) ? slot : slot - 36;
        *id = c->inv_id[idx]; *cnt = c->inv_cnt[idx];
    } else { *id = 0; *cnt = 0; }
}

static void slot_set(mc_client_t *c, int slot, int16_t id, uint8_t cnt, bool push)
{
    if (slot >= 1 && slot <= 4) { c->cg_id[slot - 1] = id; c->cg_cnt[slot - 1] = cnt; }
    else if (slot >= 9 && slot <= 44) {
        int idx = (slot <= 35) ? slot : slot - 36;
        c->inv_id[idx] = id; c->inv_cnt[idx] = cnt;
    }
    if (push) send_set_slot(c, slot, id > 0 ? id : -1, (int8_t)cnt, 0);
}

/* 重算合成输出并推送 slot 0（含 4 方向旋转匹配） */
static void recalc_output(mc_client_t *c)
{
    int16_t g[4];
    for (int i = 0; i < 4; i++) g[i] = c->cg_id[i];
    int found = -1;
    for (int r = 0; r < 4 && found < 0; r++) {
        int map[4];
        switch (r) {
        case 0: map[0]=0; map[1]=1; map[2]=2; map[3]=3; break;
        case 1: map[0]=1; map[1]=3; map[2]=0; map[3]=2; break;  /* 270° */
        case 2: map[0]=3; map[1]=2; map[2]=1; map[3]=0; break;  /* 180° */
        case 3: map[0]=2; map[1]=0; map[2]=3; map[3]=1; break;  /* 90° */
        }
        for (int i = 0; i < (int)(sizeof(s_recipes) / sizeof(s_recipes[0])); i++) {
            int ok = 1;
            for (int k = 0; k < 4; k++) {
                if (g[k] != s_recipes[i].in[map[k]]) { ok = 0; break; }
            }
            if (ok) { found = i; break; }
        }
    }
    if (found >= 0) {
        c->out_id = s_recipes[found].out_id;
        c->out_cnt = s_recipes[found].out_cnt;
        send_set_slot(c, 0, c->out_id, c->out_cnt, 0);
    } else {
        c->out_id = 0; c->out_cnt = 0;
        send_set_slot(c, 0, -1, 0, 0);
    }
}

/* 拿走合成结果：扣材料、清输出、重算；out_id/out_cnt 返回结果 */
static void craft_take_result(mc_client_t *c, int16_t *out_id, int8_t *out_cnt)
{
    *out_id = c->out_id;
    *out_cnt = c->out_cnt;
    for (int i = 0; i < 4; i++) {
        if (c->cg_id[i] > 0) {
            c->cg_cnt[i]--;
            if (c->cg_cnt[i] <= 0) { c->cg_id[i] = 0; c->cg_cnt[i] = 0; }
            send_set_slot(c, 1 + i, c->cg_id[i] > 0 ? c->cg_id[i] : -1, (int8_t)c->cg_cnt[i], 0);
        }
    }
    c->out_id = 0; c->out_cnt = 0;
    recalc_output(c);
}

/* 窗口点击处理（窗口 0） */
static void handle_click(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                         int16_t held_id, int8_t held_cnt)
{
    (void)button;
    if (slot < 0 || slot > 44) return;
    if (slot >= 5 && slot <= 8) return;      /* 盔甲槽暂不支持 */

    /* shift 点击（mode 1）：结果/材料快速入背包 */
    if (mode == 1) {
        if (slot == 0 && c->out_id > 0) {
            int16_t oid; int8_t ocnt;
            craft_take_result(c, &oid, &ocnt);
            give_item(c, oid, ocnt);
            ESP_LOGI(TAG, "shift 合成：%d×%d 入背包", oid, ocnt);
        } else if (slot >= 1 && slot <= 4 && c->cg_id[slot - 1] > 0) {
            give_item(c, c->cg_id[slot - 1], (int8_t)c->cg_cnt[slot - 1]);
            c->cg_id[slot - 1] = 0; c->cg_cnt[slot - 1] = 0;
            send_set_slot(c, slot, -1, 0, 0);
            recalc_output(c);
        }
        return;
    }
    if (mode != 0) return;                   /* 拖拽等暂不支持 */

    int16_t sid; uint8_t scnt;
    slot_get(c, slot, &sid, &scnt);

    if (held_id <= 0) {                      /* 空手：拿起 */
        if (slot == 0) {
            if (c->out_id > 0) {
                int16_t oid; int8_t ocnt;
                craft_take_result(c, &oid, &ocnt);
                ESP_LOGI(TAG, "取走合成结果 %d×%d", oid, ocnt);
            }
        } else if (sid > 0) {
            slot_set(c, slot, 0, 0, true);
            if (slot >= 1 && slot <= 4) recalc_output(c);
        }
        return;
    }

    /* 手持物品：放下/堆叠/交换 */
    if (slot == 0) return;                   /* 输出槽只读 */
    if (sid == held_id) {
        int total = (int)scnt + held_cnt;
        if (total > 64) total = 64;
        slot_set(c, slot, held_id, (uint8_t)total, true);
        if (slot >= 1 && slot <= 4) recalc_output(c);
    } else {
        slot_set(c, slot, held_id, (uint8_t)held_cnt, true);
        if (slot >= 1 && slot <= 4) recalc_output(c);
    }
}
"""
assert old in s, 'give_item anchor not found'
s = s.replace(old, new, 1)

# 2) case 0x0D Close Window + 0x0E Click Window（插在 case 0x0A 后）
old = """    case 0x0A:                      /* Animation */
    case 0x13:                      /* Player Abilities */"""
new = """    case 0x0A:                      /* Animation */
    case 0x0D: {                    /* Close Window（客户端）：合成材料回收 */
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
    }
    case 0x0E: {                    /* Click Window：窗口点击 */
        uint8_t wid, button, mode;
        int16_t slot, action, cid;
        int8_t ccnt = 0;
        if (!rd_u8(&wid)) break;
        if (!rd_i16p(&slot)) break;
        if (!rd_u8(&button)) break;
        if (!rd_i16p(&action)) break;
        if (!rd_u8(&mode)) break;
        if (!rd_i16p(&cid)) break;
        if (cid >= 0) { int16_t dmg; uint8_t nbt; rd_i8(&ccnt); rd_i16p(&dmg); rd_u8(&nbt); }
        ESP_LOGI(TAG, "click win=%d slot=%d btn=%d act=%d mode=%d held=%d x%d",
                 wid, slot, button, action, mode, cid, ccnt);
        if (wid == 0) handle_click(c, slot, button, mode, cid, ccnt);
        break;
    }
    case 0x13:                      /* Player Abilities */"""
assert old in s, '0x0A anchor not found'
s = s.replace(old, new, 1)

# 3) enter_login 初始化合成状态
old = """    /* 背包初始化 */
    memset(c->inv_id, 0, sizeof(c->inv_id));
    memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
    c->current_item = 0;"""
new = """    /* 背包初始化 */
    memset(c->inv_id, 0, sizeof(c->inv_id));
    memset(c->inv_cnt, 0, sizeof(c->inv_cnt));
    c->current_item = 0;

    /* 合成初始化 */
    memset(c->cg_id, 0, sizeof(c->cg_id));
    memset(c->cg_cnt, 0, sizeof(c->cg_cnt));
    c->out_id = 0; c->out_cnt = 0;"""
assert old in s, 'login init anchor not found'
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_proto.c: crafting system v1 added')
