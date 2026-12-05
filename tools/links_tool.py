#!/usr/bin/env python3
"""Signed ESP-NOW links table for fx3u-node.

Blob read by firmware/fx3u-node/main/links.c accept_table():
    "FXL1" | ver u32 LE | signature 64 B (raw r||s) | JSON {"links": [...]}
The signature is ECDSA P-256 over SHA-256("FXL1" | ver | JSON), with the release key
(~/.config/fx3u-node/release-key.pem); the node checks it with the public key in its image.

    tools/links_tool.py check links.json
    tools/links_tool.py sign links.json --ver 2 --out table.bin
    tools/links_tool.py verify table.bin
    tools/links_tool.py defaults --station PLC1     # schema v3 "plc" rows from stations/config.py
    tools/links_tool.py image table.json            # 192 words D206..D397
    tools/links_tool.py self-test
The node takes the blob from the retained topic fx3u/<station>/links/table (a higher ver only).
"""
import argparse
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fx_release import KEY_DIR, public_raw, sign, verify  # noqa: E402

TYPES = {'single', 'double', 'triple', 'long'}
TYPE_NO = {'single': 1, 'double': 2, 'triple': 3, 'long': 4}
PLC_ACTIONS = {'toggle': 0, 'on': 1, 'off': 2, 'group': 3}  # stations/config.py TABLE['actions']
PLC_ROWS, TBL_WORDS = 96, 192
ACTIONS = {'follow', 'toggle', 'on', 'off'}
# the node takes one MQTT message of at most CONFIG_MQTT_BUFFER_SIZE 4096 B (topic + blob)
STATION_LEN, MAX_LINKS, TABLE_MAX = 16, 64, 4000


def check(table):
    """The same rules as links.c parse_table / fl_link_check (schema v2):
    row = src, type, in -> dst, zone, action. Own station rows (src == dst) are allowed: the node
    applies its own virtual bits too (e.g. long press -> group off). Long allows only on/off."""
    rows = table.get('links')
    if not isinstance(rows, list):
        raise ValueError('"links" must be a list')
    if len(rows) > MAX_LINKS:
        raise ValueError(f'more than {MAX_LINKS} links')
    for i, r in enumerate(rows):
        for k, t in (('src', str), ('dst', str), ('in', int), ('zone', int), ('type', str), ('action', str)):
            if not isinstance(r.get(k), t) or isinstance(r.get(k), bool):
                raise ValueError(f'row {i}: field {k}')
        if not (0 < len(r['src']) <= STATION_LEN and 0 < len(r['dst']) <= STATION_LEN):
            raise ValueError(f'row {i}: station name length')
        for k in ('src', 'dst'):  # firmware name_ok: a-z 0-9 _ -
            if not all(c.islower() or c.isdigit() or c in '_-' for c in r[k]) or not r[k].isascii():
                raise ValueError(f'row {i}: station name characters (a-z0-9_-)')
        if not (0 <= r['in'] <= 23 and 0 <= r['zone'] <= 23):
            raise ValueError(f'row {i}: in/zone 0..23')
        if r['type'] not in TYPES or r['action'] not in ACTIONS:
            raise ValueError(f'row {i}: type/action')
        if r['type'] == 'long' and r['action'] not in ('on', 'off'):
            raise ValueError(f'row {i}: long allows only on/off')
    if 'plc' in table or 'station' in table:
        check_plc(table)


ACT_NAME = {v: k for k, v in PLC_ACTIONS.items()}
TYPE_NAME = {v: k for k, v in TYPE_NO.items()}


def encode_plc(rows):
    """Readable rows -> compact blob rows [type 1..4, in, mask, action 0..3, ref]."""
    out = []
    for r in rows:
        m = 0
        for z in r['zones']:
            m |= 1 << z
        out.append([TYPE_NO[r['type']], r['in'], m, PLC_ACTIONS[r['action']], r.get('ref', 0)])
    return out


def decode_plc(rows):
    """Compact blob rows -> readable rows; ValueError on a bad shape (then check_plc checks the rest)."""
    out = []
    for i, x in enumerate(rows if isinstance(rows, list) else [None]):
        # integral numbers like the firmware (cJSON gives 1.0 and 1 the same value)
        if not isinstance(x, list) or len(x) != 5 or \
                not all(isinstance(v, int) and not isinstance(v, bool) and 0 <= v < 1 << 24 or
                        isinstance(v, float) and v.is_integer() and 0 <= v < 1 << 24 for v in x):
            raise ValueError(f'plc row {i}: [type, in, mask, action, ref]')
        t, b, m, a, ref = (int(v) for v in x)
        if not 0 <= b <= 23 or not 0 <= ref <= 23:
            raise ValueError(f'plc row {i}: in/ref 0..23')
        if t not in TYPE_NAME or a not in ACT_NAME or not 0 < m < 1 << 24:
            raise ValueError(f'plc row {i}: type/action/mask')
        r = {'type': TYPE_NAME[t], 'in': b, 'zones': [z for z in range(24) if m >> z & 1], 'action': ACT_NAME[a]}
        if a == PLC_ACTIONS['group']:
            r['ref'] = ref
        elif ref:
            raise ValueError(f'plc row {i}: ref only for group')
        out.append(r)
    return out


def check_plc(table):
    """Schema v3: own station rows executed by the PLC interpreter.
    {"station": "plc1", "plc": [{"type", "in", "zones": [...], "action", "ref"?}]}"""
    st, rows = table.get('station'), table.get('plc')
    if not isinstance(st, str) or not 0 < len(st) <= STATION_LEN or not st.isascii() or \
            not all(c.islower() or c.isdigit() or c in '_-' for c in st):
        raise ValueError('"station" missing or bad')
    if not isinstance(rows, list) or len(rows) > PLC_ROWS:
        raise ValueError(f'"plc" must be a list of <= {PLC_ROWS} rows')
    seen = set()
    for i, r in enumerate(rows):
        if not isinstance(r, dict) or set(r) - {'type', 'in', 'zones', 'action', 'ref'}:
            raise ValueError(f'plc row {i}: fields')
        t, b, z, a = r.get('type'), r.get('in'), r.get('zones'), r.get('action')
        if not isinstance(t, str) or not isinstance(a, str) or t not in TYPES or a not in PLC_ACTIONS:
            raise ValueError(f'plc row {i}: type/action (follow is not in the PLC)')
        if not isinstance(b, int) or isinstance(b, bool) or not 0 <= b <= 23:
            raise ValueError(f'plc row {i}: in 0..23')
        if not isinstance(z, list) or not z or \
                not all(isinstance(x, int) and not isinstance(x, bool) and 0 <= x <= 23 for x in z) or \
                len(set(z)) != len(z):
            raise ValueError(f'plc row {i}: zones 0..23, not empty, unique')
        if a == 'group':
            ref = r.get('ref')
            if not isinstance(ref, int) or isinstance(ref, bool) or not 0 <= ref <= 23:
                raise ValueError(f'plc row {i}: group needs ref 0..23')
        elif 'ref' in r:
            raise ValueError(f'plc row {i}: ref only for group')
        if t == 'long' and a not in ('on', 'off'):
            raise ValueError(f'plc row {i}: long allows only on/off')
        if (t, b) in seen:
            raise ValueError(f'plc row {i}: second row for {t} {b}')
        seen.add((t, b))


def ver16(ver):
    """The PLC keeps a 16-bit version, never 0 (D593 = 0 means no commit)."""
    return (ver - 1) % 65535 + 1


def image(rows):
    """192 words for D206..D397 (and the stage D400..D591): row r = 24*(type-1) + in,
    lo = zones 0..15, hi = zones 16..23 | action << 8 | ref << 10. No row = 0 0 (nothing)."""
    w = [0] * TBL_WORDS
    for x in rows:
        r = 24 * (TYPE_NO[x['type']] - 1) + x['in']
        m = 0
        for z in x['zones']:
            m |= 1 << z
        w[2 * r] = m & 0xFFFF
        w[2 * r + 1] = (m >> 16) & 0xFF | PLC_ACTIONS[x['action']] << 8 | x.get('ref', 0) << 10
    return w


def sum16(img):
    """D592 -> D205: 16-bit sum of the 192 words (the node compares D203/D205 with ver16/sum)."""
    return sum(img) & 0xFFFF


def defaults(prog_name):
    """PLC rows equal to the fixed assignments in stations/config.py (migration)."""
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'stations'))
    import config as c
    rows = []
    for b in range(c.N_BUTTONS):
        g = c.group_single_for(prog_name, b)
        if g:
            rows.append({'type': 'single', 'in': b, 'zones': list(g['zones']), 'action': 'group', 'ref': g['ref']})
        elif c.single_zones_for(prog_name, b):
            rows.append({'type': 'single', 'in': b, 'zones': list(c.single_zones_for(prog_name, b)),
                         'action': 'toggle'})
        if c.double_zones_for(prog_name, b):
            rows.append({'type': 'double', 'in': b, 'zones': list(c.double_zones_for(prog_name, b)),
                         'action': 'toggle'})
        if c.long_off_zones_for(prog_name, b):
            rows.append({'type': 'long', 'in': b, 'zones': list(c.long_off_zones_for(prog_name, b)),
                         'action': 'off'})
    return rows


def self_test():
    p1 = defaults('PLC1')
    t = {'links': [], 'station': 'plc1', 'plc': p1}
    check(t)
    x5 = [r for r in p1 if r['in'] == 5]
    assert {'type': 'single', 'in': 5, 'zones': [5, 6], 'action': 'group', 'ref': 6} in x5
    assert {'type': 'double', 'in': 5, 'zones': [6], 'action': 'toggle'} in x5
    assert {'type': 'single', 'in': 17, 'zones': [17, 18], 'action': 'group', 'ref': 17} in p1
    p2 = defaults('PLC2')
    assert p2 == [{'type': 'single', 'in': b, 'zones': [b], 'action': 'toggle'} for b in range(24)]
    w = image(p1)
    assert w[2 * 5:2 * 5 + 2] == [0x60, 3 << 8 | 6 << 10]        # single X5: Y5+Y6 group ref 6
    assert w[2 * 17:2 * 17 + 2] == [0, 0x06 | 3 << 8 | 17 << 10]  # single X21: zones 17,18 (hi byte)
    assert w[2 * (24 + 5):2 * (24 + 5) + 2] == [0x40, 0]          # double X5: toggle Y6
    assert w[2 * 23 + 1] == 0x80 and w[2 * 48] == 0               # single 23 -> bit 7 of hi; triple empty
    assert sum16([0xFFFF, 2]) == 1 and sum16(image(p2)) == (sum(1 << b for b in range(16)) + 255) & 0xFFFF
    assert ver16(1) == 1 and ver16(65535) == 65535 and ver16(65536) == 1
    bad = [
        [{'type': 'single', 'in': 1, 'zones': [1], 'action': 'toggle'}] * 2,
        [{'type': 'single', 'in': 1, 'zones': [1], 'action': 'follow'}],
        [{'type': 'long', 'in': 1, 'zones': [1], 'action': 'toggle'}],
        [{'type': 'single', 'in': 1, 'zones': [1], 'action': 'on', 'ref': 1}],
        [{'type': 'single', 'in': 1, 'zones': [1], 'action': 'group'}],
        [{'type': 'single', 'in': 1, 'zones': [], 'action': 'on'}],
        [{'type': 'single', 'in': 24, 'zones': [1], 'action': 'on'}],
        [{'type': 'single', 'in': 1, 'zones': [1, 1], 'action': 'on'}],
        [{'type': 'single', 'in': 1, 'zones': [True], 'action': 'on'}],
        [{'type': 'single', 'in': 1, 'zones': [1], 'action': 'on', 'x': 1}],
        [{'type': t, 'in': b, 'zones': [0], 'action': 'on'} for t in ('single', 'double', 'triple', 'long')
         for b in range(24)] + [{'type': 'single', 'in': 0, 'zones': [0], 'action': 'on'}],
    ]
    for rows in bad:
        try:
            check({'links': [], 'station': 'plc1', 'plc': rows})
        except ValueError:
            continue
        raise AssertionError(f'accepted: {rows[:2]}')
    for st in (None, '', 'PLC1', 'x' * 17):
        try:
            check({'links': [], 'station': st, 'plc': []})
        except ValueError:
            continue
        raise AssertionError(f'station accepted: {st!r}')
    assert decode_plc(encode_plc(p1)) == p1
    for bad in ([[1, 0, 0, 0, 0]], [[5, 0, 1, 0, 0]], [[1, 0, 1, 4, 0]], [[1, 0, 1, 0, 3]], [[1, 0, 1 << 24, 0, 0]],
                [[1, 0, 1, 0]], [[1, 0, True, 0, 0]], {}):
        try:
            decode_plc(bad)
        except ValueError:
            continue
        raise AssertionError(f'decoded: {bad}')
    full = [{'type': t, 'in': b, 'zones': list(range(24)), 'action': 'group', 'ref': 23}
            for t in ('single', 'double', 'triple', 'long') for b in range(24)]
    full = [r if r['type'] != 'long' else dict(r, action='off', ref=None) for r in full]
    for r in full:
        if r.get('ref') is None:
            r.pop('ref', None)
    check({'links': [], 'station': 'plc1', 'plc': full})
    body = json.dumps({'links': [], 'station': 'plc1', 'plc': encode_plc(full)}, separators=(',', ':')).encode()
    assert len(body) + 72 <= TABLE_MAX, len(body)
    print(f'full table (96 rows, 24 zones each), compact: {len(body) + 72} B (TABLE_MAX {TABLE_MAX})')
    print('links_tool self-test: PASS')


def build(table, ver, key_path):
    check(table)
    if 'plc' in table:
        table = dict(table, plc=encode_plc(table['plc']))
    body = json.dumps(table, separators=(',', ':'), ensure_ascii=True).encode()
    head = b'FXL1' + struct.pack('<I', ver)
    sig = sign(key_path, head + body)
    blob = head + sig + body
    if len(blob) > TABLE_MAX:
        raise ValueError(f'table {len(blob)} B > {TABLE_MAX} B')
    if not verify(public_raw(key_path), head + body, sig):
        raise RuntimeError('own signature check failed')
    return blob


def verify_blob(blob, pub):
    if blob[:4] != b'FXL1' or len(blob) < 74:
        raise ValueError('format')
    ver = struct.unpack('<I', blob[4:8])[0]
    if not verify(pub, blob[:8] + blob[72:], blob[8:72]):
        raise ValueError('signature')
    table = json.loads(blob[72:])
    if 'plc' in table:
        table['plc'] = decode_plc(table['plc'])
    check(table)
    return ver, table


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    c = sub.add_parser('check')
    c.add_argument('json')
    s = sub.add_parser('sign')
    s.add_argument('json')
    s.add_argument('--ver', type=int, required=True)
    s.add_argument('--out', required=True)
    s.add_argument('--key', default=str(KEY_DIR / 'release-key.pem'))
    v = sub.add_parser('verify')
    v.add_argument('blob')
    v.add_argument('--key', default=str(KEY_DIR / 'release-key.pem'))
    d = sub.add_parser('defaults', help='PLC rows from stations/config.py (migration)')
    d.add_argument('--station', required=True, help='PLC1, PLC2 ...')
    im = sub.add_parser('image', help='192 words for D206..D397 from a v3 table')
    im.add_argument('json')
    sub.add_parser('self-test')
    a = ap.parse_args()
    if a.cmd == 'self-test':
        self_test()
    elif a.cmd == 'defaults':
        print(json.dumps({'station': a.station.lower(), 'plc': defaults(a.station)}, indent=1))
    elif a.cmd == 'image':
        t = json.loads(Path(a.json).read_text())
        check_plc(t)
        img = image(t['plc'])
        print(' '.join('%04X' % x for x in img), '| sum %04X' % sum16(img))
    elif a.cmd == 'check':
        check(json.loads(Path(a.json).read_text()))
        print('ok')
    elif a.cmd == 'sign':
        if not 0 < a.ver < 2**32:
            ap.error('--ver 1..2^32-1')
        blob = build(json.loads(Path(a.json).read_text()), a.ver, a.key)
        Path(a.out).write_bytes(blob)
        print(f'signed ver {a.ver}: {len(blob)} B -> {a.out}')
    else:
        ver, table = verify_blob(Path(a.blob).read_bytes(), public_raw(a.key))
        print(f'ok ver {ver}, {len(table["links"])} links')


if __name__ == '__main__':
    main()
