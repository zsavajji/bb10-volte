#!/usr/bin/env python3
"""Checks our generic ePDG proposal list against the public ePDG scan at https://vowifi.mobileatlas.eu/.

A development aid, never shipped: the phone finds its gateway in DNS and offers the fixed list in
src/carrier_profile.c (k_epdg_template). This script answers two questions from the scan:

  coverage            how many scanned ePDGs accepted a proposal that is on our list, entry by entry,
                      and what the rest chose instead (re-run it after touching the list)
  plmn MCC MNC        what one network's ePDGs accepted, and whether our list covers it (for a
                      tester's IKE failure)

The scan's CSV takeout (about 5 GB) is downloaded once with --download into re/mobileatlas/ (gitignored);
the accepted proposals are then cached in re/mobileatlas/accepted.json. The takeout needs the API key the
site's own download button uses, read from its takeout.js on each download.

Only proposals cellular-control can parse from a profile count: cipher aes-128/aes-256, hash and prf
sha1/sha256, DH 1, 2, 5, 14, 19-26. The scan shows the one proposal each ePDG picked from the scanner's long
offer, per DH group, so real coverage is at least what this prints.

Usage: python3 -I tools/epdg_scan.py [--download] coverage | plmn 302 220
"""
import csv
import io
import json
import os
import re
import sys
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIR = os.path.join(ROOT, 're', 'mobileatlas')
TAKEOUT = os.path.join(DIR, 'takeout-csv.zip')
ACCEPTED = os.path.join(DIR, 'accepted.json')
PROFILE_SRC = os.path.join(ROOT, 'src', 'carrier_profile.c')
SITE = 'https://vowifi.mobileatlas.eu'

# IANA transform ids (RFC 7296) to the names a BB10 carrier profile uses.
CIPHER = {('12', '128'): 'aes-128', ('12', '256'): 'aes-256', ('12', '192'): 'aes-192', ('3', ''): '3des'}
INTEG = {'1': 'md5', '2': 'sha1', '12': 'sha256', '13': 'sha384', '14': 'sha512', '5': 'aes-xcbc'}
PRF = {'1': 'md5', '2': 'sha1', '5': 'sha256', '6': 'sha384', '7': 'sha512', '4': 'aes-xcbc'}


def download():
    os.makedirs(DIR, exist_ok=True)
    js = urllib.request.urlopen(SITE + '/static/js/takeout.js', timeout=60).read().decode()
    key = re.search(r'API_KEY\s*=\s*"([^"]+)"', js).group(1)
    url = SITE + '/api/v1/takeout/csv?api_key=' + key
    tmp = TAKEOUT + '.part'
    with urllib.request.urlopen(url, timeout=600) as r, open(tmp, 'wb') as f:
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
    os.replace(tmp, TAKEOUT)
    if os.path.exists(ACCEPTED):
        os.remove(ACCEPTED)
    print('downloaded', TAKEOUT, os.path.getsize(TAKEOUT), 'bytes')


def name(table, key):
    return table.get(key, '?' + '/'.join(key) if isinstance(key, tuple) else '?' + key)


def accepted():
    """{server_id: {"ip", "mcc", "mnc", "operator", "country", "proposals": [[cipher, hash, prf, dh, observed]]}}"""
    if os.path.exists(ACCEPTED):
        return json.load(open(ACCEPTED))
    if not os.path.exists(TAKEOUT):
        sys.exit('no takeout: run with --download first')
    z = zipfile.ZipFile(TAKEOUT)
    servers = {}
    for r in csv.DictReader(io.TextIOWrapper(z.open('epdg_server.csv'), encoding='utf-8')):
        servers[r['id']] = {'ip': r['target_ip'], 'mcc': r['mcc'], 'mnc': r['mnc'], 'operator': r['operator'],
                            'country': r['iso3'], 'proposals': {}}
    # The newest accepted proposal per server and DH variant, over all vantage points.
    for r in csv.DictReader(io.TextIOWrapper(z.open('latest_epdg_result.csv'), encoding='utf-8')):
        s = servers.get(r['server_id'])
        if not s or not r['encr_id']:
            continue
        p = [name(CIPHER, (r['encr_id'], r['encr_key_len'])), name(INTEG, r['integ_id']), name(PRF, r['prf_id']),
             r['dh_group'], r['observed_at'][:10]]
        old = s['proposals'].get(r['dh_variant'])
        if not old or p[4] > old[4]:
            s['proposals'][r['dh_variant']] = p
    out = {k: dict(v, proposals=sorted(v['proposals'].values())) for k, v in servers.items()}
    json.dump(out, open(ACCEPTED, 'w'))
    return out


def our_list():
    src = open(PROFILE_SRC).read()
    found = re.findall(r'IKE\("([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\)', src)
    if not found:
        sys.exit('no IKE(...) entries found in ' + PROFILE_SRC)
    return [tuple(e) for e in found]


def covered_by(server, entries):
    return {tuple(p[:4]) for p in server['proposals']} & set(entries)


def coverage():
    # Keyed by server row: one gateway IP can serve several networks.
    servers = {k: s for k, s in accepted().items() if s['proposals']}
    entries = our_list()
    print(f'{len(servers)} ePDGs (network + IP) accepted a proposal in the scan; our list has {len(entries)} entries\n')
    seen = set()
    for i, e in enumerate(entries, 1):
        new = [k for k, s in servers.items() if k not in seen and covered_by(s, [e])]
        seen.update(new)
        print(f'{i:2} {"/".join(e):34} +{len(new):4}  {100 * len(seen) / len(servers):5.1f}%')
    left = [s for k, s in servers.items() if k not in seen]
    print(f'\nnot covered: {len(left)} ePDGs; what they picked, per ePDG (md5, 3des, aes-192 and DH 15/16 cannot be '
          f'written in a profile):')
    picks = {}
    for s in left:
        for pick in {'/'.join(p[:3]) for p in s['proposals']}:
            picks[pick] = picks.get(pick, 0) + 1
    for k, n in sorted(picks.items(), key=lambda x: -x[1])[:10]:
        print(f'   {n:4}  {k}')


def plmn(mcc, mnc):
    entries = our_list()
    want = (f'{int(mcc):03d}', f'{int(mnc):03d}')
    hits = [s for s in accepted().values()
            if s['mcc'].isdigit() and s['mnc'].isdigit() and (f'{int(s["mcc"]):03d}', f'{int(s["mnc"]):03d}') == want]
    if not hits:
        print(f'epdg.epc.mnc{want[1]}.mcc{want[0]}.pub.3gppnetwork.org is not in the scan')
        return
    print(f'{hits[0]["operator"]} ({hits[0]["country"]}) epdg.epc.mnc{want[1]}.mcc{want[0]}.pub.3gppnetwork.org')
    for s in sorted(hits, key=lambda s: s['ip']):
        if not s['proposals']:
            print(f'  {s["ip"]:40} no answer to the scanner (maybe home-country only)')
            continue
        ok = covered_by(s, entries)
        print(f'  {s["ip"]:40} {"covered by " + ", ".join("/".join(e) for e in sorted(ok)) if ok else "NOT covered"}')
        for p in sorted({tuple(p) for p in s['proposals']}):  # one line per pick, whatever DH probe saw it
            print(f'      {"/".join(p[:4]):34} seen {p[4]}')


def main(argv):
    if argv and argv[0] == '--download':
        download()
        argv = argv[1:]
    if argv == ['coverage']:
        coverage()
    elif len(argv) == 3 and argv[0] == 'plmn':
        plmn(argv[1], argv[2])
    elif argv:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
