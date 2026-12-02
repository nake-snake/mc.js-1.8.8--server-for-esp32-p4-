# -*- coding: utf-8 -*-
import io, os
os.chdir(r'C:\esp32_test')
p = r'main\mc_proto.c'
s = io.open(p, encoding='utf-8').read()

old = (
'void mc_proto_on_packet(mc_client_t *c, const uint8_t *data, size_t len)\n'
'{\n'
'    if (!c->active) return;\n'
'    if (c->state == CS_MC_PLAY) {\n'
'        handle_packet(c, data, len);\n'
'    }\n'
'}\n'
)
new = (
'void mc_proto_on_packet(mc_client_t *c, const uint8_t *data, size_t len)\n'
'{\n'
'    if (!c->active) return;\n'
'    if (c->state == CS_MC_PLAY) {\n'
'        if (len > 0) ESP_LOGI(TAG, "rx pkt len=%d id=%d", (int)len, data[0]);\n'
'        handle_packet(c, data, len);\n'
'    }\n'
'}\n'
)
assert old in s, 'anchor not found'
s = s.replace(old, new, 1)
io.open(p, 'w', encoding='utf-8').write(s)
print('OK')
