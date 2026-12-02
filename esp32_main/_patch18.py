# -*- coding: utf-8 -*-
"""patch18：chunk 只发 section 0（y 0-15）→ payload 12544B，远小于 TCP_SND_BUF 49152，一次写完"""
import io

path = 'main/mc_world188.c'
s = io.open(path, encoding='utf-8', errors='replace').read()

old = """    uint16_t mask = 0;
    for (int s = 0; s < MC_Y_MAX / MC_SEC_Y; s++) {
        if (s <= 3) {
            mask |= (uint16_t)(1u << s);
        }
    }
"""
new = """    /* 世界只有 y=0..3 方块（基岩/泥土/草），全部位于 section 0（y 0-15）。
       只发 section 0：payload = 12288+256 = 12544B << TCP_SND_BUF(49152)，
       避免大帧触发 LWIP 非阻塞写挂起（EINPROGRESS）导致整帧丢弃。 */
    uint16_t mask = 0x0001;
"""
assert old in s, 'pattern not found'
s = s.replace(old, new)
io.open(path, 'w', encoding='utf-8', newline='').write(s)
print('[OK] mc_world188.c: mask -> 0x0001 (only section 0)')
