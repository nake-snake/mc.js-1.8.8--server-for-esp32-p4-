# -*- coding: utf-8 -*-
"""patch26：Join Game entityId 编码修复（改回 Int）
   1.8 S01PacketJoinGame 的 Entity ID 是 Int(4B)（客户端 readInt）
   上一轮误改成 varint 导致客户端按 Int 读 4 字节全错位 -> 卡登录超时
   改回 pb_i32
"""
import io

p = 'main/mc_proto.c'
s = io.open(p, encoding='utf-8', errors='replace').read()

old = """    pb_varint(&b, 0x01);
    pb_varint(&b, c->entity_id);        /* 1.8 Join Game: entityId 是 VarInt */"""
new = """    pb_varint(&b, 0x01);
    pb_i32(&b, c->entity_id);           /* 1.8 Join Game: entityId 是 Int(4B) */"""
assert old in s, 'join game varint not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8', newline='').write(s)
print('[OK] patch26: Join Game entityId -> Int(4B)')
