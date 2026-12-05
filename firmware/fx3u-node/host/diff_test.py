#!/usr/bin/env python3
"""Differential test: the pinned Python reference Session.deploy and the C port drive the same
deterministic emulator (libfxemu.so). The request sequences on the wire must be identical after
collapsing runs of F501 state polls; outcomes (ok, recovered, final mode, PLC image) must match.

The Python side mirrors what fx3u CLI does before deploy: purge, ENQ/ACK, CPU version read,
and qualify_full_region() for the 32000 B layout.
"""
import argparse
import os
import ctypes
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SCENARIOS = ['ok', 'enq_nak2', 'stop_ignored', 'run_ignored', 'write_flip', 'badsum_write',
             'silent_write', 'nak_write', 'not_run', 'preflight', 'ok_16k', 'silent_write_16k']
F501 = bytes.fromhex('024635303130303036300343')[:10]  # STX 'F50100060'


class EmuPort:
    def __init__(self, lib, emu):
        self.lib, self.emu = lib, emu
        self.dtr = self.rts = False

    def write(self, data):
        buf = ctypes.create_string_buffer(bytes(data), len(data))
        self.lib.fxemu_feed(self.emu, buf, len(data))
        return len(data)

    def read(self, n):
        buf = ctypes.create_string_buffer(max(n, 1))
        k = self.lib.fxemu_take(self.emu, buf, n)
        if not k:
            time.sleep(0.01)  # like a serial timeout; avoids a busy loop until the 3 s deadline
        return buf.raw[:k]

    def reset_input_buffer(self):
        while self.read(512):
            pass

    def close(self):
        pass


def normalize(frames):
    out = []
    for f in frames:
        token = 'F501*' if f.startswith(F501) else f.hex()
        if token == 'F501*' and out and out[-1] == 'F501*':
            continue
        out.append(token)
    return out


def run_python(lib, name, tmp):
    from fx3u.client import Session  # reference implementation
    emu = lib.fxemu_new()
    size = ctypes.c_uint32()
    layout = ctypes.c_int()
    expected = ctypes.create_string_buffer(32)
    candidate = ctypes.create_string_buffer(32000)
    if '16k' in name and 'FX_HEADER_BIN' not in os.environ:
        return None  # the Python reference needs the real qualified header
    rc = lib.fxemu_setup_scenario(emu, name.encode(), candidate, ctypes.byref(size), expected,
                                  ctypes.byref(layout))
    if rc == 1:
        lib.fxemu_free(emu)
        return None
    assert rc == 0, name
    port = EmuPort(lib, emu)
    log_path = Path(tmp) / f'{name}.py.jsonl'
    with open(log_path, 'w', encoding='utf-8') as log:
        session = Session(port, log)
        port.reset_input_buffer()
        session.handshake()
        assert session.read(0x0E02, 2) == bytes.fromhex('f75e')
        if layout.value:
            session.qualify_full_region()
        cand = candidate.raw[:size.value]
        out_dir = Path(tmp) / f'{name}-py'
        try:
            session.deploy(cand, expected.raw.hex(), out_dir, decoder=lambda data: None)
        except Exception:
            pass
    result = out_dir / 'result.json'
    # deploy raises before writing result.json when it refuses during preflight (nothing touched)
    report = json.loads(result.read_text(encoding='utf-8')) if result.exists() else {'ok': False}
    prog = ctypes.create_string_buffer(32000)
    lib.fxemu_get_prog(emu, prog, size.value)
    plc_is_candidate = prog.raw[:size.value] == cand
    lib.fxemu_free(emu)
    frames = [bytes.fromhex(json.loads(line)['tx']) for line in log_path.read_text().splitlines() if line]
    return {'ok': bool(report.get('ok')), 'recovered': bool(report.get('recovered')),
            'final': {'RUN': 1, 'STOP': 0}.get(report.get('final_cpu_mode'), -1),
            'plc_is_candidate': plc_is_candidate, 'frames': normalize(frames)}


def run_c(c_test, name, tmp):
    trace = Path(tmp) / f'{name}.c.txt'
    proc = subprocess.run(['setarch', os.uname().machine, '-R', c_test, 'trace', name, str(trace)], capture_output=True, text=True)
    if proc.returncode == 77:
        return None
    if proc.returncode:
        raise RuntimeError(proc.stderr)
    info = json.loads(proc.stdout.strip().splitlines()[-1])
    frames = [bytes.fromhex(line) for line in trace.read_text().splitlines() if line]
    return {'ok': bool(info['ok']), 'recovered': bool(info['recovered']), 'final': info['final'],
            'plc_is_candidate': bool(info['plc_is_candidate']), 'frames': normalize(frames)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--lib', required=True)
    ap.add_argument('--c-test', required=True)
    ap.add_argument('--repo', required=True)
    ap.add_argument('--ref-src', default=str(Path.home() / 'code/plc-workbench/src'))
    args = ap.parse_args()
    # Reference: the canonical plc-workbench checkout, not the older pinned wheel,
    # whose deploy lacks the full image read in STOP. The commit is printed as evidence.
    ref = Path(args.ref_src).resolve()
    sys.path.insert(0, str(ref))
    head = subprocess.run(['git', '-C', str(ref), 'rev-parse', '--short', 'HEAD'], capture_output=True,
                          text=True).stdout.strip()
    dirty = subprocess.run(['git', '-C', str(ref), 'status', '--porcelain', '--', 'fx3u'], capture_output=True,
                           text=True).stdout.strip()
    print(f'reference: {ref} at {head}{" (dirty)" if dirty else ""}')
    lib = ctypes.CDLL(args.lib)
    lib.fxemu_new.restype = ctypes.c_void_p
    for fn in ('fxemu_free', 'fxemu_feed', 'fxemu_take', 'fxemu_get_prog', 'fxemu_setup_scenario'):
        getattr(lib, fn).argtypes = None
    lib.fxemu_free.argtypes = [ctypes.c_void_p]
    lib.fxemu_feed.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
    lib.fxemu_take.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
    lib.fxemu_take.restype = ctypes.c_size_t
    lib.fxemu_get_prog.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
    lib.fxemu_setup_scenario.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                                         ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p]
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name in SCENARIOS:
            py = run_python(lib, name, tmp)
            c = run_c(args.c_test, name, tmp)
            if py is None or c is None:
                print(f'SKIP diff {name} (real program header not available)')
                continue
            same = py == c
            if not same:
                failures += 1
                for key in ('ok', 'recovered', 'final', 'plc_is_candidate'):
                    if py[key] != c[key]:
                        print(f'  {key}: python={py[key]} c={c[key]}')
                if py['frames'] != c['frames']:
                    i = next((k for k, (a, b) in enumerate(zip(py['frames'], c['frames'])) if a != b),
                             min(len(py['frames']), len(c['frames'])))
                    print(f'  frames differ at {i}: python={py["frames"][i:i+2]} c={c["frames"][i:i+2]}'
                          f' (len {len(py["frames"])} vs {len(c["frames"])})')
            print(f'{"PASS" if same else "FAIL"} diff {name}: {len(c["frames"])} wire frames, ok={c["ok"]},'
                  f' recovered={c["recovered"]}, final={c["final"]}')
    print(f'differential: {failures} failures')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
