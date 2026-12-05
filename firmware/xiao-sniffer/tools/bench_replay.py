#!/usr/bin/env python3
"""Bench layer: drive the sniffer WITHOUT a PLC.

Two USB-UART adapters (3.3 V TTL!) play a synthetic PC<->PLC session into the XIAO RX pins:
  --req-port  -> XIAO D2 (net R,  requests PC->PLC)
  --resp-port -> XIAO D1 (net D,  responses PLC->PC)
Common GND. Then the script polls http://<sniffer>/api/devices and checks the decoded values.

Frames follow docs/modules/fx3u-programming-protocol.md (same builder as fx3u/client.py).
This script never talks to a PLC; do not point the ports at a real programming port.

Example (Windows Python, COM numbers from Device Manager):
  py bench_replay.py --req-port COM7 --resp-port COM8 --host fx3u-sniffer.local --baud 9600
"""
import argparse
import json
import sys
import time
import urllib.request


def frame(payload: str) -> bytes:
    body = payload.encode('ascii') + b'\x03'
    return b'\x02' + body + f'{sum(body) & 255:02X}'.encode()


def session(cycle: int):
    """Yields (request_bytes, response_bytes, expected) for one polling cycle."""
    d100 = (123 + cycle) & 0xFFFF
    x = (0x05 + cycle) & 0xFF
    yield b'\x05', b'\x06', None
    yield frame('0008003'), frame(f'{x:02X}0000'), ('0080', f'{x:02X}0000')
    yield frame('000A003'), frame('010000'), ('00A0', '010000')
    yield frame('010C804'), frame(f'{d100 & 255:02X}{d100 >> 8:02X}0000'), ('10C8', f'{d100 & 255:02X}{d100 >> 8:02X}0000')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--req-port', required=True)
    ap.add_argument('--resp-port', required=True)
    ap.add_argument('--host', default='fx3u-sniffer.local')
    ap.add_argument('--baud', type=int, default=9600)
    ap.add_argument('--cycles', type=int, default=50)
    ap.add_argument('--corrupt-every', type=int, default=0, help='inject a bad checksum every N cycles (fault test)')
    a = ap.parse_args()

    import serial  # pyserial
    kw = dict(baudrate=a.baud, bytesize=7, parity='E', stopbits=1, timeout=0.2)
    req, resp = serial.Serial(a.req_port, **kw), serial.Serial(a.resp_port, **kw)
    expected = {}
    for c in range(a.cycles):
        for rq, rs, exp in session(c):
            if a.corrupt_every and c % a.corrupt_every == 0 and exp:
                rs = rs[:-1] + (b'0' if rs[-1:] != b'0' else b'1')
                exp = None
            req.write(rq); req.flush()
            time.sleep(0.01)
            resp.write(rs); resp.flush()
            time.sleep(0.02)
            if exp:
                expected[exp[0]] = exp[1]
    time.sleep(0.5)

    with urllib.request.urlopen(f'http://{a.host}/api/devices', timeout=5) as r:
        dev = {e['addr']: e['hex'] for e in json.load(r)['reads']}
    with urllib.request.urlopen(f'http://{a.host}/api/status', timeout=5) as r:
        status = json.load(r)
    ok = all(dev.get(k) == v for k, v in expected.items())
    print(json.dumps({'expected': expected, 'decoded': dev, 'status': status}, indent=1))
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
