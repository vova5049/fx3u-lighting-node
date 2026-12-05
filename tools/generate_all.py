#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""CLI: generuje CSV (program + komentarze) dla wszystkich stacji z
stations/config.py i mape I/O w docs/io_maps/. Faza 1 — bez sieci.

Uzycie:  python3 tools/generate_all.py   (z katalogu glownego repo)
"""
import os
import sys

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

OUT_DIR = os.path.join(REPO_ROOT, 'stations', 'out')
IO_MAP_PATH = os.path.join(REPO_ROOT, 'docs', 'io_maps', 'station_io_map.md')


def write_io_map(prog, prog_name):
    os.makedirs(os.path.dirname(IO_MAP_PATH), exist_ok=True)
    rows = prog.device_map()
    lines = [
        '# Mapa I/O — uklad Fazy 1 (identyczny na kazdej stacji)',
        '',
        'Wygenerowane z `tools/generate_all.py` (przyklad: stacja `%s`).' % prog_name,
        'Etykiety stref to placeholdery — podmienic po otrzymaniu realnej mapy obiektu.',
        '',
        '| Modul | Symbol | Urzadzenie | Komentarz |',
        '|---|---|---|---|',
    ]
    for mod, name, dev, com in rows:
        lines.append('| %s | %s | %s | %s |' % (mod, name, dev, com))
    with open(IO_MAP_PATH, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')
    print('Zapisano mape I/O:', IO_MAP_PATH, '(%d wierszy)' % len(rows))


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    for i, st in enumerate(STATIONS):
        name = st['prog_name']
        station_number = st['station_number'] if ENABLE_COMPUTER_LINK else None
        prog, zones = build_station(name, N_BUTTONS, WINDOW, LONG_PRESS,
                                     single_zones_for, double_zones_for, long_off_zones_for,
                                     station_number=station_number,
                                     auto_off_hours_for=auto_off_hours_for, group_single_for=group_single_for,
                                     enable_cmd_diag=ENABLE_CMD_DIAG,
                                     cmd_seq_reg=CMD_SEQ_REG, cmd_last_reg=CMD_LAST_REG,
                                 vspace=vspace_for(name, i))
        prog_csv, com_csv = prog.compile(name)
        prog_path = os.path.join(OUT_DIR, '%s.csv' % name)
        com_path = os.path.join(OUT_DIR, '%s_COMMENT.csv' % name)
        write_utf16(prog_path, prog_csv)
        write_utf16(com_path, com_csv)
        print('Stacja %-6s (%s): %d stref -> %s' % (name, st['label'], len(zones), prog_path))
        if i == 0:
            write_io_map(prog, name)


if __name__ == '__main__':
    main()
