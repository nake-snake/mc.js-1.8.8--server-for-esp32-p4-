# -*- coding: utf-8 -*-
"""patch23：两处根因修复
   1) pb_position 布局错误：原 x<<38|z<<12|y，客户端解包是 x<<38|y<<26|z（dig 同款）
      → 发 (8,4,8) 客户端读 (8,0,32772)（崩溃报告实证），影响 spawn + 0x23 block change
   2) 掉落物 itemId 传 state（id<<4|meta 扩展值）而非纯 id：
      客户端物品注册表 HSG key = id<<4|meta（与方块 HL$ 同构，崩溃报告实证 getItemById(纯id)=undefined）
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# ---- 1) pb_position 布局 ----
old1 = """static bool pb_position(pbuf *b, int x, int y, int z)
{
    uint64_t v = (((uint64_t)(x & 0x3FFFFFF)) << 38)
               | (((uint64_t)(z & 0x3FFFFFF)) << 12)
               | ((uint64_t)(y & 0xFFF));
    return pb_i64(b, (int64_t)v);
}"""
new1 = """static bool pb_position(pbuf *b, int x, int y, int z)
{
    /* EaglercraftX PackedPosition：x<<38 | y<<26 | z（与 dig 0x07 客户端解包一致） */
    uint64_t v = (((uint64_t)(x & 0x3FFFFFF)) << 38)
               | (((uint64_t)(y & 0xFFF)) << 26)
               | ((uint64_t)(z & 0x3FFFFFF));
    return pb_i64(b, (int64_t)v);
}"""
assert old1 in s, 'pb_position not found'
s = s.replace(old1, new1, 1)

# ---- 2) 掉落物传 state 扩展值 ----
old2 = """            ESP_LOGI(TAG, "dig done: block id=%d at (%d,%d,%d)", old_id, x, y, z);
            if (old_id != B_AIR && mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {
                mc_broadcast_block_change(x, y, z);
                spawn_dropped_item(x, y, z, old_id);
            }"""
new2 = """            ESP_LOGI(TAG, "dig done: block id=%d state=%d at (%d,%d,%d)", old_id, old_st, x, y, z);
            if (old_id != B_AIR && mc_world_set_block(x, y, z, BLK_STATE(B_AIR, 0))) {
                mc_broadcast_block_change(x, y, z);
                spawn_dropped_item(x, y, z, old_st);   /* 物品注册表 key = id<<4|meta = state */
            }"""
assert old2 in s, 'dig done pattern not found'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch23: pb_position layout + item state ext-id')
