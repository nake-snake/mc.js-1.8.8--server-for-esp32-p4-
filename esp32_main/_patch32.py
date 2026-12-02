# -*- coding: utf-8 -*-
"""patch32：修复合成复制 bug
根因：点输出槽时客户端本地已把结果放光标（0x0E 的 held_id=结果物品），
     服务器原逻辑"输出槽只读直接 return"，导致材料没扣、输出没清 → 无限复制。
修复：slot==0 且 out_id>0 → 无条件 craft_take_result（扣材料/清网格/重算输出）。
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """    int16_t sid; uint8_t scnt;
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
    if (slot == 0) return;                   /* 输出槽只读 */"""

new = """    /* 输出槽：客户端点它时已把结果放光标，服务器必须扣材料清网格（不分空手/手持） */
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

    /* 手持物品：放下/堆叠/交换 */"""

assert old in s, 'handle_click mode0 anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch32: crafting duplication bug fixed')
