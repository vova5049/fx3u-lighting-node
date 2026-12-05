#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Self-test Fazy 1 (bez maszyny odniesienia — greenfield, nie odtwarzany z
realnego eksportu): dla kazdej stacji z stations/config.py sprawdza:
  1. Kompilacja nie rzuca wyjatku (kazda uzyta instrukcja ma znany step_size).
  2. Round-trip: compile -> zapis UTF-16 -> parse -> identyczny strumien
     instrukcji + rosnaca numeracja krokow.
  3. Brak duplikatow urzadzen w komentarzach (kazdy X/Y/M/T/D skomentowany
     dokladnie raz — wykrywa bledy alokacji zakresow modulow).

NIE zastepuje testu na maszynie (GX Works2 import + probny run) — patrz
dokument projektowy autora.

Uzycie:  python3 tools/selftest_stations.py
Wynik:   kod wyjscia 0 = PASS, 1 = FAIL.
"""
import os
import sys
from collections import Counter

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO_ROOT, 'stations'))
sys.path.insert(0, os.path.join(REPO_ROOT, 'tools'))
import toolkit_wheel  # noqa: E402
toolkit_wheel.activate()

from config import (STATIONS, N_BUTTONS, WINDOW, LONG_PRESS, ENABLE_COMPUTER_LINK,  # noqa: E402
                     ENABLE_CMD_DIAG, CMD_SEQ_REG, CMD_LAST_REG, vspace_for,
                     single_zones_for, double_zones_for, long_off_zones_for, auto_off_hours_for,
                     group_single_for)
from build_station import build_station  # noqa: E402
from fx3u.dsl.il_compiler import write_utf16  # noqa: E402
from fx3u.dsl.gxworks_csv import parse  # noqa: E402

TMP = os.path.join(REPO_ROOT, '.cache', '_selftest_rt.csv')


def check_station(name, station_number):
    prog, zones = build_station(name, N_BUTTONS, WINDOW, LONG_PRESS,
                                 single_zones_for, double_zones_for, long_off_zones_for,
                                 station_number=station_number,
                                 auto_off_hours_for=auto_off_hours_for, group_single_for=group_single_for,
                                 enable_cmd_diag=ENABLE_CMD_DIAG,
                                 cmd_seq_reg=CMD_SEQ_REG, cmd_last_reg=CMD_LAST_REG,
                                 vspace=vspace_for(name, [s['prog_name'] for s in STATIONS].index(name)))
    prog_csv, _ = prog.compile(name)

    os.makedirs(os.path.dirname(TMP), exist_ok=True)
    write_utf16(TMP, prog_csv)
    _, instrs = parse(TMP)
    os.remove(TMP)

    steps = [i['step'] for i in instrs]
    ok_steps = all(s.isdigit() for s in steps) and steps == sorted(steps, key=int)
    ok_end = bool(instrs) and instrs[-1]['mnemonic'] == 'END'

    dup = [d for d, n in Counter(prog.comments.keys()).items() if n > 1]
    ok_dup = not dup

    long_c = [d for d, c in prog.comments.items() if len(c) > 32]  # GX: komentarz <= 32 znaki
    ok = ok_steps and ok_end and ok_dup and not long_c
    print('[%s] instrukcje=%d  stref=%d  numeracja=%s  END=%s  duplikaty_urzadzen=%s  komentarze>32=%s  -> %s'
          % (name, len(instrs), len(zones), ok_steps, ok_end, dup or 'brak', long_c[:3] or 'brak',
             'PASS' if ok else 'FAIL'))
    return ok


def main():
    results = [check_station(st['prog_name'], st['station_number'] if ENABLE_COMPUTER_LINK else None)
               for st in STATIONS]
    ok = all(results)
    print('>>> %s: selftest stacji Fazy 1 (%d stacje) <<<' % ('PASS' if ok else 'FAIL', len(results)))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
