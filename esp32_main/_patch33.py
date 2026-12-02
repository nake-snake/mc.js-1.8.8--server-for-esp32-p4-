# -*- coding: utf-8 -*-
"""patch33：修复 held_id 含义搞反的 bug + 支持拖拽
根因：原版 MC clickedItem = 操作后光标物品。
  - 拿起（槽清空→光标有物）：held_id > 0
  - 放下（光标有物→槽清空）：held_id = -1
我之前搞反了，导致拿起时被当成"放下"堆叠 → 翻倍。
修复：服务器维护 cursor_id/cursor_cnt，按正确逻辑处理；同时支持 mode=5 拖拽。
"""
import io

# ============ mc_ws.h ============
p = 'main/mc_ws.h'
s = io.open(p, encoding='utf-8', errors='replace').read()
old = """    /* 随身 2×2 合成（窗口 slot 1-4 = 网格，slot 0 = 输出） */
    int16_t cg_id[4];
    uint8_t cg_cnt[4];
    int16_t out_id;
    int8_t out_cnt;
"""
new = """    /* 随身 2×2 合成（窗口 slot 1-4 = 网格，slot 0 = 输出） */
    int16_t cg_id[4];
    uint8_t cg_cnt[4];
    int16_t out_id;
    int8_t out_cnt;

    /* 服务器侧光标物品（与客户端光标同步） */
    int16_t cursor_id;
    uint8_t cursor_cnt;
"""
assert old in s
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_ws.h: cursor fields added')

# ============ mc_proto.c ============
p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# 1) enter_login 初始化 cursor
old = """    /* 合成初始化 */
    memset(c->cg_id, 0, sizeof(c->cg_id));
    memset(c->cg_cnt, 0, sizeof(c->cg_cnt));
    c->out_id = 0; c->out_cnt = 0;"""
new = """    /* 合成初始化 */
    memset(c->cg_id, 0, sizeof(c->cg_id));
    memset(c->cg_cnt, 0, sizeof(c->cg_cnt));
    c->out_id = 0; c->out_cnt = 0;

    /* 光标初始化 */
    c->cursor_id = 0; c->cursor_cnt = 0;"""
assert old in s
s = s.replace(old, new, 1)

# 2) 重写 handle_click
old = """/* 窗口点击处理（窗口 0） */
static void handle_click(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                         int16_t held_id, int8_t held_cnt)
{
    (void)button;
    ESP_LOGI(TAG, "[click] slot=%d btn=%d mode=%d held=%d x%d out=%d",
             slot, button, mode, held_id, held_cnt, c->out_id);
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

    /* 输出槽：客户端点它时已把结果放光标，服务器必须扣材料清网格（不分空手/手持） */
    if (slot == 0) {
        if (c->out_id > 0) {
            int16_t oid; int8_t ocnt;
            craft_take_result(c, &oid, &ocnt);
            ESP_LOGI(TAG, "取走合成结果 %d×%d", oid, ocnt);
        }
        return;
    }

    int16_t sid; uint8_t scnt;
    slot_get(c, slot, &sid, &scnt);

    if (held_id <= 0) {                      /* 空手：拿起 */
        if (sid > 0) {
            slot_set(c, slot, 0, 0, true);
            if (slot >= 1 && slot <= 4) recalc_output(c);
        }
        return;
    }

    /* 手持物品：放下/堆叠/交换 */
    if (sid == held_id) {
        int total = (int)scnt + held_cnt;
        if (total > 64) total = 64;
        slot_set(c, slot, held_id, (uint8_t)total, true);
        if (slot >= 1 && slot <= 4) recalc_output(c);
    } else {
        slot_set(c, slot, held_id, (uint8_t)held_cnt, true);
        if (slot >= 1 && slot <= 4) recalc_output(c);
    }
}"""

new = """/* 窗口点击处理（窗口 0）
 * 关键：clickedItem(held_id) = 操作后光标物品。
 *   held > 0  = 操作后光标有物 = 刚从槽拿起 → 槽清空，cursor = held
 *   held = -1 = 操作后光标空   = 刚把光标放下 → 槽 = cursor，cursor 清空
 */
static void handle_click(mc_client_t *c, int slot, uint8_t button, uint8_t mode,
                         int16_t held_id, int8_t held_cnt)
{
    ESP_LOGI(TAG, "[click] slot=%d btn=%d mode=%d held=%d x%d cursor=%d x%d out=%d",
             slot, button, mode, held_id, held_cnt, c->cursor_id, c->cursor_cnt, c->out_id);
    if (slot < 0 || slot > 44) return;
    if (slot >= 5 && slot <= 8) return;      /* 盔甲槽暂不支持 */

    /* shift 点击（mode 1）：快速移动 */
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

    /* 拖拽（mode 5）：btn=1 经过槽 → 从 cursor 分 1 个到该槽 */
    if (mode == 5) {
        if (button == 1 && c->cursor_id > 0 && c->cursor_cnt > 0) {
            int16_t sid; uint8_t scnt;
            slot_get(c, slot, &sid, &scnt);
            if ((sid == 0 || sid == c->cursor_id) && scnt < 64) {
                slot_set(c, slot, c->cursor_id, scnt + 1, true);
                c->cursor_cnt--;
                if (c->cursor_cnt <= 0) { c->cursor_id = 0; c->cursor_cnt = 0; }
                if (slot >= 1 && slot <= 4) recalc_output(c);
            }
        }
        return;
    }

    if (mode != 0) return;

    /* 输出槽（slot 0）特殊：点它拿走结果 */
    if (slot == 0) {
        if (held_id > 0 && c->out_id > 0) {
            int16_t oid; int8_t ocnt;
            craft_take_result(c, &oid, &ocnt);
            /* 结果已到客户端光标，服务器 cursor 同步 */
            c->cursor_id = oid;
            c->cursor_cnt = ocnt;
            ESP_LOGI(TAG, "取走合成结果 %d×%d → cursor", oid, ocnt);
        }
        return;
    }

    /* 普通槽（slot 1-4, 9-44） */
    if (held_id > 0) {
        /* 操作后光标有物 = 刚从该槽拿起 → 槽清空，cursor = held */
        c->cursor_id = held_id;
        c->cursor_cnt = (uint8_t)held_cnt;
        slot_set(c, slot, 0, 0, true);
        if (slot >= 1 && slot <= 4) recalc_output(c);
    } else {
        /* 操作后光标空 = 刚把 cursor 放下到该槽 */
        if (c->cursor_id > 0) {
            int16_t sid; uint8_t scnt;
            slot_get(c, slot, &sid, &scnt);
            if (sid == 0) {
                slot_set(c, slot, c->cursor_id, c->cursor_cnt, true);
            } else if (sid == c->cursor_id) {
                int total = (int)scnt + c->cursor_cnt;
                if (total > 64) total = 64;
                slot_set(c, slot, sid, (uint8_t)total, true);
            } else {
                /* 交换：原槽物品到 cursor（但 clickedItem=-1 表示光标空，不处理交换） */
                slot_set(c, slot, c->cursor_id, c->cursor_cnt, true);
            }
            c->cursor_id = 0; c->cursor_cnt = 0;
            if (slot >= 1 && slot <= 4) recalc_output(c);
        }
    }
}"""

assert old in s, 'handle_click anchor not found'
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_proto.c: handle_click rewritten (correct held semantics + drag support)')
