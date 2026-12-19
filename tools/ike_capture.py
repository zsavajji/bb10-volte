#!/usr/bin/env python3
"""Decodes the IKE packets in a debug report's ike.txt (written by pkg-debug/data/ike-capture.sh in a -debug package:
tcpdump -n -tttt -x text, as the phone's tcpdump 3.9.8 cannot decode IKEv2).

One line per packet, in time order: time, source > destination, and for IKE the SPIs (first 4 bytes), exchange, flags
(I initiator, R response), message id and length; for IKE_SA_INIT, the only cleartext exchange, also its payloads: SA
proposals, KE group, notifies, nonce and vendor ID lengths. ICMP unreachable errors show their code and the destination
they quote. The report prints the encrypted packets without their bytes: their line is the one tcpdump printed (time,
addresses, size). A packet with a hex line the report's scrub changed (6+ ASCII-digit bytes become <digits>) cannot be
read: it is skipped and counted.

Usage: python3 -I tools/ike_capture.py <ike.txt> [-w out.pcap]   (-w: the readable packets as a pcap, for Wireshark)
       python3 -I tools/ike_capture.py --selftest
"""
import io
import ipaddress
import re
import struct
import sys
from datetime import datetime

EXCHANGES = {34: 'IKE_SA_INIT', 35: 'IKE_AUTH', 36: 'CREATE_CHILD_SA', 37: 'INFORMATIONAL'}
PAYLOADS = {33: 'SA', 34: 'KE', 35: 'IDi', 36: 'IDr', 37: 'CERT', 38: 'CERTREQ', 39: 'AUTH', 40: 'Nonce', 41: 'N',
            42: 'D', 43: 'V', 44: 'TSi', 45: 'TSr', 46: 'SK', 47: 'CP', 48: 'EAP', 53: 'SKF'}
DH = {1: 'MODP768', 2: 'MODP1024', 5: 'MODP1536', 14: 'MODP2048', 15: 'MODP3072', 16: 'MODP4096', 19: 'ECP256',
      20: 'ECP384', 21: 'ECP521'}
TRANSFORMS = {1: ('ENCR', {3: '3DES', 12: 'AES-CBC', 13: 'AES-CTR', 18: 'AES-GCM-8', 19: 'AES-GCM-12', 20: 'AES-GCM-16'}),
              2: ('PRF', {1: 'HMAC-MD5', 2: 'HMAC-SHA1', 4: 'AES128-XCBC', 5: 'HMAC-SHA2-256', 6: 'HMAC-SHA2-384',
                          7: 'HMAC-SHA2-512'}),
              3: ('INTEG', {1: 'HMAC-MD5-96', 2: 'HMAC-SHA1-96', 12: 'HMAC-SHA2-256-128', 13: 'HMAC-SHA2-384-192',
                            14: 'HMAC-SHA2-512-256'}),
              4: ('DH', DH),
              5: ('ESN', {})}
PROTOCOLS = {1: 'IKE', 2: 'AH', 3: 'ESP'}
# IANA "IKEv2 Notify Message Types".
NOTIFIES = {1: 'UNSUPPORTED_CRITICAL_PAYLOAD', 4: 'INVALID_IKE_SPI', 5: 'INVALID_MAJOR_VERSION', 7: 'INVALID_SYNTAX',
            9: 'INVALID_MESSAGE_ID', 11: 'INVALID_SPI', 14: 'NO_PROPOSAL_CHOSEN', 17: 'INVALID_KE_PAYLOAD',
            24: 'AUTHENTICATION_FAILED', 36: 'INTERNAL_ADDRESS_FAILURE', 43: 'TEMPORARY_FAILURE',
            16384: 'INITIAL_CONTACT', 16388: 'NAT_DETECTION_SOURCE_IP', 16389: 'NAT_DETECTION_DESTINATION_IP',
            16390: 'COOKIE', 16404: 'MULTIPLE_AUTH_SUPPORTED', 16406: 'REDIRECT_SUPPORTED', 16407: 'REDIRECT',
            16408: 'REDIRECTED_FROM', 16430: 'IKEV2_FRAGMENTATION_SUPPORTED', 16431: 'SIGNATURE_HASH_ALGORITHMS'}
ICMP_CODES = {0: 'net', 1: 'host', 2: 'protocol', 3: 'port', 4: 'needs fragmentation', 9: 'net prohibited',
              10: 'host prohibited', 13: 'prohibited'}

HEADER = re.compile(r'(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{6}) ')  # tcpdump -tttt
HEXLINE = re.compile(r'\s+0x([0-9a-f]+):\s+(.*?)\s*$')  # tcpdump -x: "\t0x0010:  c0a8 0175 ..."
HEXDATA = re.compile(r'(?:[0-9a-f]{4} )*[0-9a-f]{2}(?:[0-9a-f]{2})?')


def name(table, n):
    return f'{n} {table[n]}' if n in table else str(n)


def u16(b):
    return struct.unpack('!H', b[:2])[0]


def addr(b):
    return str(ipaddress.ip_address(bytes(b)))


def trim(ip):
    """Drops the Ethernet padding after the IP packet."""
    if len(ip) >= 20 and ip[0] >> 4 == 4:
        return ip[:u16(ip[2:])]
    if len(ip) >= 40 and ip[0] >> 4 == 6:
        return ip[:40 + u16(ip[4:])]
    return ip


def read_packets(lines):
    """The readable packets as [(time, IP packet)], those printed without bytes as [(time, what tcpdump said)], and how
    many could not be read."""
    packets = []  # [time, bytes, readable, what tcpdump said]
    for line in lines:
        m = HEADER.match(line)
        if m:
            packets.append([m[1], bytearray(), True, line[m.end():].strip()])
            continue
        m = HEXLINE.match(line)
        if m and packets:
            p = packets[-1]
            if int(m[1], 16) == len(p[1]) and HEXDATA.fullmatch(m[2]):
                p[1] += bytes.fromhex(m[2])
            else:
                p[2] = False
    good = [(t, trim(bytes(b))) for t, b, ok, _ in packets if ok and b]
    bare = [(t, said) for t, b, ok, said in packets if ok and not b]
    return good, bare, len(packets) - len(good) - len(bare)


def sa(b):
    proposals = []
    while len(b) >= 8:
        plen, (num, proto, spi_size, _) = u16(b[2:]), b[4:8]
        t, transforms = b[8 + spi_size:plen], []
        while len(t) >= 8:
            tlen, ttype, tid = u16(t[2:]), t[4], u16(t[6:])
            label, ids = TRANSFORMS.get(ttype, (f'type {ttype}', {}))
            s = f'{label} {name(ids, tid)}'
            if t[8:10] == b'\x80\x0e':  # key length attribute
                s += f'-{u16(t[10:])}'
            transforms.append(s)
            if tlen < 8:
                break
            t = t[tlen:]
        proposals.append(f'#{num} {PROTOCOLS.get(proto, proto)}: ' + ', '.join(transforms))
        if plen < 8:
            break
        b = b[plen:]
    return '[' + '; '.join(proposals) + ']'


def notify(b):
    spi_size, ntype = b[1], u16(b[2:])
    data = b[4 + spi_size:]
    s = f'N {name(NOTIFIES, ntype)}'
    if ntype == 17 and len(data) >= 2:
        return s + f' wants DH {name(DH, u16(data))}'
    if ntype == 16407 and len(data) >= 2:  # gateway identity: type 1 IPv4, 2 IPv6, 3 FQDN
        gw = data[2:2 + data[1]]
        return s + ' to ' + (gw.decode('ascii', 'replace') if data[0] == 3 else addr(gw))
    return s + (f' ({len(data)} bytes)' if data else '')


def payloads(np, b):
    out = []
    while np and len(b) >= 4:
        nxt, plen = b[0], u16(b[2:])
        if plen < 4:
            out.append(f'{name(PAYLOADS, np)} bad length {plen}')
            break
        body = b[4:plen]
        if np == 33:
            out.append('SA ' + sa(body))
        elif np == 34:
            out.append(f'KE {name(DH, u16(body))} ({len(body) - 4} bytes)')
        elif np == 41:
            out.append(notify(body))
        else:
            out.append(f'{PAYLOADS.get(np, np)} {len(body)} bytes')
        np, b = nxt, b[plen:]
    return out


def ike(b):
    ispi, rspi, np, version, exchange, flags, mid, length = struct.unpack('!8s8sBBBBII', b[:28])
    if version >> 4 != 2:
        return f'IKE version {version >> 4}.{version & 15} exchange {exchange}'
    flag = ('I' if flags & 0x08 else '') + ('R' if flags & 0x20 else '')
    s = (f'{EXCHANGES.get(exchange, f"exchange {exchange}")} [{flag}] spi {ispi[:4].hex()}/{rspi[:4].hex()} '
         f'mid {mid} len {length}')
    if exchange != 34:
        return s + f' first payload {PAYLOADS.get(np, np)}'
    if len(b) < length:
        return s + f' truncated at {len(b)} bytes (an IP fragment?)'
    return s + ': ' + ', '.join(payloads(np, b[28:length]))


def describe(time, ip):
    if ip[0] >> 4 == 4:
        proto, src, dst, l4 = ip[9], addr(ip[12:16]), addr(ip[16:20]), ip[(ip[0] & 15) * 4:]
        offset = u16(ip[6:]) & 0x1fff
        if offset:
            return f'{time} {src} > {dst} IP fragment at {offset * 8}, protocol {proto}'
    elif ip[0] >> 4 == 6:
        proto, src, dst, l4 = ip[6], addr(ip[8:24]), addr(ip[24:40]), ip[40:]
    else:
        return f'{time} not IP ({len(ip)} bytes)'
    if proto == 17:
        sport, dport = struct.unpack('!HH', l4[:4])
        data, s = l4[8:], f'{time} {src}:{sport} > {dst}:{dport} '
        if 500 in (sport, dport):
            return s + ike(data)
        if 4500 in (sport, dport) and data[:4] == bytes(4):
            return s + ike(data[4:])
        return s + f'UDP {len(data)} bytes, not IKE'
    if proto == 1 and l4[0] == 3:
        q = l4[8:]  # the packet it is about, from its IP header
        s = f'{time} {src} > {dst} ICMP unreachable {name(ICMP_CODES, l4[1])}'
        if l4[1] == 4:
            s += f' (mtu {u16(l4[6:])})'
        s += f' for {addr(q[16:20])}'
        if q[9] == 17:
            s += f' udp port {u16(q[(q[0] & 15) * 4 + 2:])}'
        return s
    if proto == 1:
        return f'{time} {src} > {dst} ICMP type {l4[0]} code {l4[1]}'
    return f'{time} {src} > {dst} protocol {proto}'


def write_pcap(f, packets):
    """Link type 101, raw IP. Times as printed, read as this computer's local time, so Wireshark here shows the same."""
    f.write(struct.pack('<IHHiIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 101))
    for t, ip in packets:
        d = datetime.strptime(t, '%Y-%m-%d %H:%M:%S.%f')
        f.write(struct.pack('<IIII', int(d.replace(microsecond=0).timestamp()), d.microsecond, len(ip), len(ip)) + ip)


def render(time, ip):
    """The packet as tcpdump -tttt -x prints it."""
    lines = [f'{time} IP selftest']
    for o in range(0, len(ip), 16):
        h = ip[o:o + 16].hex()
        lines.append(f'\t0x{o:04x}:  ' + ' '.join(h[i:i + 4] for i in range(0, len(h), 4)))
    return lines


def selftest():
    phone, gw = ipaddress.ip_address('192.168.1.117').packed, ipaddress.ip_address('198.51.100.7').packed

    def ip4(src, dst, proto, payload):
        return struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(payload), 1, 0x4000, 64, proto, 0, src, dst) + payload

    def udp(port, payload):
        return struct.pack('!HHHH', port, port, 8 + len(payload), 0) + payload

    def payload(next_type, body):  # the generic header names the type of the payload after it
        return struct.pack('!BBH', next_type, 0, 4 + len(body)) + body

    def transform(more, ttype, tid, attrs=b''):
        return struct.pack('!BBHBBH', 3 if more else 0, 0, 8 + len(attrs), ttype, 0, tid) + attrs

    def ike_msg(rspi, np, flags, body):
        return struct.pack('!8s8sBBBBII', bytes.fromhex('0102030405060708'), rspi, np, 0x20, 34, flags, 0,
                           28 + len(body)) + body

    trs = (transform(1, 1, 12, struct.pack('!HH', 0x800e, 256)) + transform(1, 2, 5) + transform(1, 3, 12) +
           transform(0, 4, 14))
    proposal = struct.pack('!BBHBBBB', 0, 0, 8 + len(trs), 1, 1, 0, 4) + trs
    request = ike_msg(bytes(8), 33, 0x08,
                      payload(34, proposal) + payload(40, struct.pack('!HH', 14, 0) + bytes(256)) +
                      payload(41, bytes(range(32))) + payload(41, struct.pack('!BBH', 0, 0, 16388) + bytes(20)) +
                      payload(0, struct.pack('!BBH', 0, 0, 16389) + bytes(20)))
    sa_init = ip4(phone, gw, 17, udp(500, request))
    # The answer on 4500, after the four zero bytes: send DH 19 instead.
    answer = ip4(gw, phone, 17, udp(4500, bytes(4) + ike_msg(bytes.fromhex('a1a2a3a4a5a6a7a8'), 41, 0x20,
                                                               payload(0, struct.pack('!BBHH', 0, 0, 17, 19)))))
    icmp = ip4(gw, phone, 1, struct.pack('!BBHI', 3, 3, 0, 0) + sa_init[:28])
    mangled = render('2026-12-18 23:42:33.000000', sa_init)
    mangled[3] = mangled[3][:12] + '<digits>'
    encrypted = '2026-12-18 23:42:34.000000 IP 192.168.1.117.4500 > 198.51.100.7.4500: UDP, length 772'
    text = (['--- /var/tmp/volte-ike.pcap0', '-- cleartext packets (IKE_SA_INIT, ICMP), in hex'] +
            render('2026-12-18 23:42:29.281000', sa_init) +
            [x + '  ' for x in render('2026-12-18 23:42:30.000000', answer + bytes(6))] +  # Ethernet padding
            render('2026-12-18 23:42:31.500000', icmp) + mangled +
            ['-- the other packets, without their bytes', encrypted])

    packets, bare, skipped = read_packets(text)
    assert (len(packets), skipped) == (3, 1), (len(packets), skipped)
    assert bare == [(encrypted[:26], encrypted[27:])], bare
    assert packets[0][1] == sa_init and packets[1][1] == answer
    out = [describe(t, ip) for t, ip in packets]
    for want in ('2026-12-18 23:42:29.281000 192.168.1.117:500 > 198.51.100.7:500 IKE_SA_INIT [I] spi 01020304/00000000 '
                 f'mid 0 len {len(request)}: ',
                 'SA [#1 IKE: ENCR 12 AES-CBC-256, PRF 5 HMAC-SHA2-256, INTEG 12 HMAC-SHA2-256-128, DH 14 MODP2048]',
                 'KE 14 MODP2048 (256 bytes), Nonce 32 bytes, N 16388 NAT_DETECTION_SOURCE_IP (20 bytes), '
                 'N 16389 NAT_DETECTION_DESTINATION_IP (20 bytes)'):
        assert want in out[0], (want, out[0])
    assert out[1].endswith('198.51.100.7:4500 > 192.168.1.117:4500 IKE_SA_INIT [R] spi 01020304/a1a2a3a4 mid 0 len 38: '
                           'N 17 INVALID_KE_PAYLOAD wants DH 19 ECP256'), out[1]
    assert out[2].endswith('198.51.100.7 > 192.168.1.117 ICMP unreachable 3 port for 198.51.100.7 udp port 500'), out[2]
    f = io.BytesIO()
    write_pcap(f, packets)
    assert len(f.getvalue()) == 24 + sum(16 + len(ip) for _, ip in packets)
    print('\n'.join(out))
    print('selftest ok')


def main(args):
    if args == ['--selftest']:
        return selftest()
    if len(args) not in (1, 3) or args[1:2] not in ([], ['-w']):
        sys.exit(__doc__)
    with open(args[0], errors='replace') as f:
        packets, bare, skipped = read_packets(f)
    out = [f'{t} {said}' for t, said in bare]
    for t, ip in packets:
        try:
            out.append(describe(t, ip))
        except (IndexError, struct.error, ValueError):
            out.append(f'{t} cannot decode ({len(ip)} bytes)')
    for line in sorted(out):  # one timeline: the report prints the encrypted packets after the others
        print(line)
    print(f'{len(packets)} packets in hex, {len(bare)} without bytes (encrypted), {skipped} unreadable (a hex line changed '
          'by the report\'s scrub, or missing)')
    if len(args) == 3:
        with open(args[2], 'wb') as f:
            write_pcap(f, packets)


if __name__ == '__main__':
    main(sys.argv[1:])
