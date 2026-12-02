# -*- coding: utf-8 -*-
"""patch25：Join Game entityId 编码修复
   S01PacketJoinGame 的 entityId 是 VarInt（1.8 协议），此前用 pb_i32 发 4 字节
   → 客户端 readVarInt 读到 0x00 → eid=0 ≠ 服务器 eid=1
   → 0x0D Collect Item 的 collector eid(1) 找不到客户端自己 → 拾取被忽略
   修复：pb_i32 → pb_varint
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """    pb_varint(&b, 0x01);
    pb_i32(&b, c->entity_id);
    pb_u8(&b, GAMEMODE);"""
new = """    pb_varint(&b, 0x01);
    pb_varint(&b, c->entity_id);        /* 1.8 Join Game: entityId 是 VarInt */
    pb_u8(&b, GAMEMODE);"""
assert old in s, 'join game pattern not found'
s = s.replace(old, new, 1)

io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch25: Join Game entityId varint')
