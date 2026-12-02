# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

# 在 enter_login 里，已有玩家循环之后，加现有掉落物广播
old = (
'    /* 已有玩家实体 + 列表 */\n'
'    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {\n'
'        if (mc_ws_clients[i].active && &mc_ws_clients[i] != c\n'
'            && mc_ws_clients[i].state == CS_MC_PLAY) {\n'
'            send_player_list_add(c, &mc_ws_clients[i]);\n'
'            send_spawn_player(c, &mc_ws_clients[i]);\n'
'        }\n'
'    }\n'
)
new = (
'    /* 已有玩家实体 + 列表 */\n'
'    for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {\n'
'        if (mc_ws_clients[i].active && &mc_ws_clients[i] != c\n'
'            && mc_ws_clients[i].state == CS_MC_PLAY) {\n'
'            send_player_list_add(c, &mc_ws_clients[i]);\n'
'            send_spawn_player(c, &mc_ws_clients[i]);\n'
'        }\n'
'    }\n'
'    /* 把当前所有掉落物发给新玩家 */\n'
'    for (int i = 0; i < MAX_ITEM_ENTS; i++) {\n'
'        if (s_items[i].active) {\n'
'            send_spawn_item(c, &s_items[i]);\n'
'            send_item_metadata(c, &s_items[i]);\n'
'        }\n'
'    }\n'
)
assert old in s, 'enter_login anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK step6')
