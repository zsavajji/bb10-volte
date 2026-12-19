#!/usr/bin/env python3
"""Send one IKE_SA_INIT shaped like BB10 iked's (one numbered proposal per entry, 4 transforms each)
and print what the gateway answers. No SIM data is in this packet.

usage: python3 -I tools/ike_probe.py <gateway ip> <group/cipher/integ/prf>[,...] [--nonce N] [--timeout S]
cipher aes128|aes256|3des; integ and prf md5|sha1|sha256. The KE uses the first proposal's group.
Stock iked sends a 64-byte nonce, ours 32 (src/wifi_patches.c, 0x6cb20). Beeline RU drops 64.
The list the daemon offers (src/carrier_profile.c) starts:
  14/aes256/sha256/sha256,14/aes128/sha256/sha256,14/aes128/sha1/sha1,14/aes128/sha1/sha256
"""
import argparse, os, socket, struct

ENCR = {"3des": (3, None), "aes128": (12, 128), "aes256": (12, 256)}
PRF = {"md5": 1, "sha1": 2, "sha256": 5}
INTEG = {"md5": 1, "sha1": 2, "sha256": 12}
KE_LEN = {1: 96, 2: 128, 5: 192, 14: 256, 15: 384, 16: 512}
NOTIFY = {7: "INVALID_SYNTAX", 14: "NO_PROPOSAL_CHOSEN", 17: "INVALID_KE_PAYLOAD", 16388: "NAT_DETECTION_SOURCE_IP",
          16389: "NAT_DETECTION_DESTINATION_IP", 16390: "COOKIE", 16430: "IKEV2_FRAGMENTATION_SUPPORTED"}


def transform(last, ttype, tid, keylen=None):
    attr = struct.pack(">HH", 0x800E, keylen) if keylen else b""
    return struct.pack(">BBHBBH", 0 if last else 3, 0, 8 + len(attr), ttype, 0, tid) + attr


def proposal(num, last, spec):
    group, cipher, integ, prf = spec.split("/")
    enc_id, keylen = ENCR[cipher]
    t = (transform(False, 4, int(group)) + transform(False, 2, PRF[prf]) +
         transform(False, 1, enc_id, keylen) + transform(True, 3, INTEG[integ]))
    return struct.pack(">BBHBBBB", 0 if last else 2, 0, 8 + len(t), num, 1, 0, 4) + t


def payload(next_type, body):
    return struct.pack(">BBH", next_type, 0, 4 + len(body)) + body


def build(specs, nonce_len):
    group = int(specs[0].split("/")[0])
    sa = b"".join(proposal(i + 1, i == len(specs) - 1, s) for i, s in enumerate(specs))
    body = (payload(34, sa) +                                                        # SA, then KE
            payload(40, struct.pack(">HH", group, 0) + os.urandom(KE_LEN[group])) +  # KE, then Nonce
            payload(41, os.urandom(nonce_len)) +                                     # Nonce, then Notify
            payload(41, struct.pack(">BBH", 0, 0, 16388) + os.urandom(20)) +         # NAT-D source
            payload(0, struct.pack(">BBH", 0, 0, 16389) + os.urandom(20)))           # NAT-D destination
    spi = os.urandom(8)
    return spi, struct.pack(">8s8sBBBBII", spi, b"\0" * 8, 33, 0x20, 34, 0x08, 0, 28 + len(body)) + body


def describe(data, spi):
    if len(data) < 28 or data[:8] != spi:
        return "not an answer to this request (%d bytes)" % len(data)
    nxt, _, exch, flags, _, _ = struct.unpack(">BBBBII", data[16:28])
    out, off = [], 28
    while nxt and off + 4 <= len(data):
        cur, (nxt, _, plen) = nxt, struct.unpack(">BBH", data[off:off + 4])
        body = data[off + 4:off + plen]
        if cur == 33:
            ts, p = [], 8 + body[6]
            while p + 8 <= len(body):
                _, _, tlen, ttype, _, tid = struct.unpack(">BBHBBH", body[p:p + 8])
                kl = struct.unpack(">H", body[p + 10:p + 12])[0] if tlen > 8 else None
                ts.append("%s=%d%s" % ({1: "encr", 2: "prf", 3: "integ", 4: "dh"}.get(ttype, ttype), tid,
                                        "/%d" % kl if kl else ""))
                p += tlen
            out.append("SA: proposal #%d %s" % (body[4], " ".join(ts)))
        elif cur == 41:
            ntype = struct.unpack(">H", body[2:4])[0]
            extra = " group %d" % struct.unpack(">H", body[4:6])[0] if ntype == 17 and len(body) >= 6 else ""
            out.append("Notify %d %s%s" % (ntype, NOTIFY.get(ntype, ""), extra))
        else:
            out.append({34: "KE", 40: "Nonce", 38: "CERTREQ", 43: "VendorID"}.get(cur, "payload %d" % cur))
        if plen < 4:
            break
        off += plen
    return "exchange %d flags 0x%02x: %s" % (exch, flags, "; ".join(out))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ip")
    ap.add_argument("proposals")
    ap.add_argument("--nonce", type=int, default=32)
    ap.add_argument("--timeout", type=float, default=6.0)
    a = ap.parse_args()
    specs = a.proposals.split(",")
    spi, msg = build(specs, a.nonce)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(a.timeout)
    s.sendto(msg, (a.ip, 500))
    head = "%s  %d proposals, %d-byte nonce, %d bytes sent -> " % (a.ip, len(specs), a.nonce, len(msg))
    try:
        data, _ = s.recvfrom(4096)
        print(head + describe(data, spi))
    except socket.timeout:
        print(head + "no answer in %.0f s" % a.timeout)


if __name__ == "__main__":
    main()
