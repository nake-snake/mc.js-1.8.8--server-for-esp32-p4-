# -*- coding: utf-8 -*-
"""patch24：0x1C Entity Metadata 格式根因修复
   客户端 ESz（readWatchedListFromPacketBuffer）实证：
   metadata 条目 = 单字节 d=(type<<5)|index（type 高3位、index 低5位），非 1.8 原版 index+type 两字节！
   旧发 0x0A 0x05 → 客户端读 type=(0x0A&0xE0)>>5=0(Byte) index=10 → index10 存成 Byte=5
   → getEntityItem() 返回数字 → ItemStack.C=undefined → 渲染读 qY 崩溃（3 次崩溃报告同源）
   修复：发 (5<<5)|10 = 0xAA 单字节 + Slot 数据
   同时：itemId 改回纯 id（1.8 协议物品 id，grass=2；客户端注册 key=FuC(HJh,item) 反向查=协议 id）
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

# ---- 1) 0x1C metadata 条目格式 ----
old1 = """    pb_varint(&b, it->entity_id);
    pb_u8(&b, 10);                      /* index 10 = EntityItem 物品槽 (1.8 DataWatcher) */
    pb_varint(&b, 5);                   /* type = Slot */
    pb_i16(&b, (int16_t)it->block_id);  /* item ID */"""
new1 = """    pb_varint(&b, it->entity_id);
    /* EaglercraftX metadata 条目：单字节 (type<<5)|index，type=5 Slot、index=10 物品槽 */
    pb_u8(&b, (5 << 5) | 10);           /* = 0xAA */
    pb_i16(&b, (int16_t)it->block_id);  /* item ID（1.8 协议物品 id，grass=2） */"""
assert old1 in s, '0x1C pattern not found'
s = s.replace(old1, new1, 1)

# ---- 2) 掉落物 itemId 改回纯 id ----
old2 = """                spawn_dropped_item(x, y, z, old_st);   /* 物品注册表 key = id<<4|meta = state */"""
new2 = """                spawn_dropped_item(x, y, z, old_id);   /* 物品注册表 key = 协议物品 id */"""
assert old2 in s, 'spawn pattern not found'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch24: 0x1C single-byte (type<<5|index) + itemId=protocol id')
