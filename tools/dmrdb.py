#!/usr/bin/env python3
"""Build the TH-D74 DMR ID database for the SD card (src/arm/sdlook.c reads it).

  dmrdb.py [--csv user.csv] [--out USERS.DB]
  dmrdb.py --nxdn [--csv nxdn.csv] [--out NXDN.DB]
  dmrdb.py --tg [--json talkgroups.json] [--out TGS.DB]

Source: RadioID.net's public user list (https://radioid.net/static/user.csv, columns
RADIO_ID,CALLSIGN,FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY); downloaded when --csv is not given.

Format (little-endian):
  header 16 B: "DMRU", u32 count, u32 record size (24), u32 0
  records sorted by id: u32 id, char call[8], char name[12]   (ASCII, space padded)
Copy it to /KENWOOD/TH-D74/0XD74/USERS.DB on the radio's card.

--nxdn: the same from RadioID.net's NXDN list (https://radioid.net/static/nxdn.csv) -> NXDN.DB, header "DMRN".

--tg: BrandMeister talkgroup names (https://api.brandmeister.network/v2/talkgroup, a JSON object
{"91": "Worldwide", ...}) -> TGS.DB: header "DMRT", records u32 id + char name[20]; copy to
/KENWOOD/TH-D74/0XD74/TGS.DB.
"""
import argparse
import csv
import io
import struct
import sys
import urllib.request

URL = 'https://radioid.net/static/user.csv'
NXDN_URL = 'https://radioid.net/static/nxdn.csv'
TG_URL = 'https://api.brandmeister.network/v2/talkgroup'
REC = struct.Struct('<I8s12s')


def ascii_field(s, n):
    s = ''.join(c if 32 <= ord(c) < 127 else '?' for c in (s or '').strip())
    return s[:n].ljust(n).encode('ascii')


def fetch(url):
    req = urllib.request.Request(url, headers={'User-Agent': 'thd74-dmrdb/1.0'})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read().decode('utf-8', errors='replace')


def build_tg(a):
    import json
    data = json.loads(open(a.json, encoding='utf-8').read() if a.json else fetch(TG_URL))
    recs = {}
    for k, v in data.items():
        try:
            tg = int(k)
        except ValueError:
            continue
        if 0 < tg <= 0xFFFFFF and isinstance(v, str) and v.strip():
            recs[tg] = v
    out = a.out or 'TGS.DB'
    with open(out, 'wb') as f:
        f.write(b'DMRT' + struct.pack('<III', len(recs), 24, 0))
        for tg in sorted(recs):
            f.write(struct.pack('<I20s', tg, ascii_field(recs[tg], 20)))
    print(f'{out}: {len(recs)} talkgroups, {16 + len(recs) * 24} bytes', file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--csv', help='local copy of user.csv or nxdn.csv (default: download)')
    ap.add_argument('--nxdn', action='store_true', help='build NXDN.DB (NXDN IDs) instead')
    ap.add_argument('--tg', action='store_true', help='build TGS.DB (BrandMeister talkgroup names) instead')
    ap.add_argument('--json', help='local copy of the BrandMeister talkgroup JSON (default: download)')
    ap.add_argument('--out')
    a = ap.parse_args()
    if a.tg:
        return build_tg(a)
    a.out = a.out or ('NXDN.DB' if a.nxdn else 'USERS.DB')
    text = open(a.csv, encoding='utf-8', errors='replace').read() if a.csv else fetch(NXDN_URL if a.nxdn else URL)
    recs = {}
    for row in csv.DictReader(io.StringIO(text)):
        try:
            rid = int(row['RADIO_ID'])
        except (KeyError, ValueError):
            continue
        if 0 < rid <= (0xFFFF if a.nxdn else 0xFFFFFF):
            recs[rid] = (row.get('CALLSIGN', ''), row.get('FIRST_NAME', ''))
    ids = sorted(recs)
    with open(a.out, 'wb') as f:
        f.write((b'DMRN' if a.nxdn else b'DMRU') + struct.pack('<III', len(ids), REC.size, 0))
        for i in ids:
            call, name = recs[i]
            f.write(REC.pack(i, ascii_field(call.upper(), 8), ascii_field(name, 12)))
    print(f'{a.out}: {len(ids)} records, {16 + len(ids) * REC.size} bytes', file=sys.stderr)


if __name__ == '__main__':
    main()
