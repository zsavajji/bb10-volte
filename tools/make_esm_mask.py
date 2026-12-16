# Writes pkg-debug/data/volte_esm.qcfg: the stock logger's Null_mask.qcfg plus one log mask, for the LTE bearer (ESM)
# messages (0xB0E2 in, 0xB0E3 out) and filler: 0xB111, 0xB114, 0xB122 and 0xB12A,
# receiver readings with no identity or cell in them. The logger writes whole 128 KB blocks only and drops the rest when
# it stops, so the few messages alone never reach the disk. About 8 KB/s idle and 60 KB/s connected (Passport). Usage: python3 tools/make_esm_mask.py <Null_mask.qcfg> <out>
import struct, sys
def frame(b):
    c = 0xffff
    for x in b:
        c ^= x
        for _ in range(8): c = (c >> 1) ^ 0x8408 if c & 1 else c >> 1
    b += struct.pack('<H', c ^ 0xffff)
    return b.replace(b'\x7d', b'\x7d\x5d').replace(b'\x7e', b'\x7d\x5e') + b'\x7e'
null = open(sys.argv[1], 'rb').read()
last = frame(b'\x60\x00')  # events off, the stock file's last command
assert null.endswith(last)
bits = bytearray((447 + 7) // 8)  # 447 LTE log codes, as in the stock mplogsvc masks
for code in (0xB0E2, 0xB0E3, 0xB111, 0xB114, 0xB122, 0xB12A): bits[(code & 0xfff) >> 3] |= 1 << (code & 7)
open(sys.argv[2], 'wb').write(null[:-len(last)] + frame(b'\x73\0\0\0' + struct.pack('<III', 3, 0xB, 447) + bytes(bits)) + last)
