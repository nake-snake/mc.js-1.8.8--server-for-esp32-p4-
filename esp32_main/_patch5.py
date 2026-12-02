# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'void mc_proto_client_closed(mc_client_t *c)\n'
'{\n'
'    if (c->state == CS_MC_PLAY) {\n'
'        char notice[80];\n'
'        snprintf(notice, sizeof(notice), "%s 退出了游戏", c->username);\n'
'        server_chat(notice);\n'
'    }\n'
'    c->state = CS_CLOSED;\n'
'}'
)
new = (
'void mc_proto_client_closed(mc_client_t *c)\n'
'{\n'
'    if (c->state == CS_MC_PLAY) {\n'
'        for (int i = 0; i < MC_WS_MAX_CLIENTS; i++) {\n'
'            mc_client_t *o = &mc_ws_clients[i];\n'
'            if (o->active && o->state == CS_MC_PLAY && o != c) {\n'
'                send_destroy_entities(o, c->entity_id);\n'
'            }\n'
'        }\n'
'        char notice[80];\n'
'        snprintf(notice, sizeof(notice), "%s 退出了游戏", c->username);\n'
'        server_chat(notice);\n'
'    }\n'
'    c->state = CS_CLOSED;\n'
'}'
)
assert old in s, 'closed anchor not found'
s = s.replace(old, new, 1)

old2 = (
'        if (c->state == CS_MC_PLAY) {\n'
'            if (now_ms - c->last_ka_ms >= KA_INTERVAL_MS) {'
)
new2 = (
'        if (c->state == CS_MC_PLAY) {\n'
'            reap_items(now_ms);\n'
'            if (now_ms - c->last_ka_ms >= KA_INTERVAL_MS) {'
)
assert old2 in s, 'tick anchor not found'
s = s.replace(old2, new2, 1)

io.open(p, 'w', encoding='utf-8').write(s)
print('OK step5')
