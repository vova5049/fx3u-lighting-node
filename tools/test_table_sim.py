#!/usr/bin/env python3
"""Wariant C: interpreter tabeli powiazan w programie PLC, test w symulatorze skanu toolkitu. exit 0 = PASS.

Poziom dowodu: symulator (nie CPU).
Obraz tabeli liczy tools/links_tool.py (ta sama funkcja co dla wezla).
"""
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'stations'))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import toolkit_wheel  # noqa: E402
toolkit_wheel.activate()
import config as c  # noqa: E402
from build_station import build_station, vspace_m  # noqa: E402
from links_tool import image, sum16, ver16, defaults  # noqa: E402
from fx3u.bytecode import Instruction  # noqa: E402
from fx3u.experimental_codec import assemble  # noqa: E402
from fx3u.sim import ScanSimulator  # noqa: E402

FAIL = []
TB = c.TABLE
VQ = c.VSPACE['d_vreq']
REQ_ON, REQ_OFF = 'D36', 'D38'


def check(cond, msg):
    print(('PASS ' if cond else 'FAIL ') + msg)
    if not cond:
        FAIL.append(msg)


def program(name, idx):
    prog, _ = build_station(name, c.N_BUTTONS, c.WINDOW, c.LONG_PRESS, c.single_zones_for, c.double_zones_for,
                            c.long_off_zones_for, vspace=c.vspace_for(name, idx),
                            group_single_for=c.group_single_for)
    return [Instruction(m, tuple(ops)) for (m, *ops) in prog.code]


def Y(z):
    return 'Y%o' % z


def ys(sim):
    return sum(int(sim.bit(Y(z))) << z for z in range(24))


def click(sim, x, hold_ms=100):
    for _ in range(hold_ms // 10):
        sim.step({x: True}, dt_ms=10)
    for _ in range(80):
        sim.step({x: False}, dt_ms=10)


def lamp(sim, t, b, scans=3):
    """HA toggles the virtual lamp (type t, button b) through D88..D95 (same path as a click)."""
    d = VQ + 2 * (t - 1) + (b >= 16)
    sim.write('D%d' % d, sim.read('D%d' % d) | 1 << (b % 16))
    for _ in range(scans):
        sim.step(dt_ms=10)


def commit(sim, rows, ver, scans=1, epoch=None):
    img = image(rows)
    for i, v in enumerate(img):
        sim.write('D%d' % (TB['d_stage'] + i), v)
    sim.write('D%d' % TB['d_commit'], sum16(img))
    sim.write('D%d' % (TB['d_commit'] + 2), epoch if epoch is not None else sim.read(c.VSPACE['d_epoch_latch']))
    sim.write('D%d' % (TB['d_commit'] + 1), ver16(ver))
    for _ in range(scans):
        sim.step(dt_ms=10)
    return img


def set_zones(sim, mask):
    """HA requests: exact zone state (OFF all, then ON mask)."""
    sim.write(REQ_OFF, 0xFFFF)
    sim.write('D39', 0xFF)
    sim.step(dt_ms=10)
    sim.write(REQ_ON, mask & 0xFFFF)
    sim.write('D37', mask >> 16)
    sim.step(dt_ms=10)
    sim.step(dt_ms=10)


def head_ok(sim, img, ver):
    h = [sim.read('D%d' % (TB['d_head'] + k)) for k in range(4)]
    rows = [sim.read('D%d' % (TB['d_rows'] + i)) for i in range(192)]
    return h == [TB['magic'], ver16(ver), ver16(ver) ^ 0xFFFF, sum16(img)] and rows == img and \
        sim.read('D%d' % (TB['d_commit'] + 1)) == 0 and sim.read('D%d' % (c.TABLE['d_work'] + 21)) == 3


def main():
    for name, idx in (('PLC1', 0), ('PLC2', 1)):
        ins = program(name, idx)
        data, _ = assemble(ins)
        check(len(data) // 2 <= 8000, f'{name}: {len(data) // 2} krokow <= 8000 (D8002=8)')
    # wlasciciel 2026-12-03: kazda forma instrukcji — rozmiar z kompilatora CSV (DSL) = rozmiar z kodera
    from fx3u.dsl.il_compiler import step_size
    for i, st in enumerate(c.STATIONS):
        prog, _ = build_station(st['prog_name'], c.N_BUTTONS, c.WINDOW, c.LONG_PRESS, c.single_zones_for,
                                c.double_zones_for, c.long_off_zones_for, vspace=c.vspace_for(st['prog_name'], i),
                                group_single_for=c.group_single_for, auto_off_hours_for=c.auto_off_hours_for)
        bad = []
        for m, *ops in prog.code:
            if m != 'END':
                d, _ = assemble([Instruction(m, tuple(ops)), Instruction('END', ())])
                if step_size(m, list(ops)) != len(d) // 2 - 1:
                    bad.append((m, *ops))
        check(not bad, f"{st['prog_name']}: rozmiar kroku CSV = koder dla kazdej instrukcji {bad[:3]}")
        from build_station import COMMENT_MAX
        longc = [cm for _, cm, *_ in prog.meta.values() if cm and len(cm) > COMMENT_MAX]
        check(not longc, f"{st['prog_name']}: komentarze <= {COMMENT_MAX} znakow {longc[:3]}")
    ins = program('PLC2', 1)
    me = 1
    sim = ScanSimulator(ins)
    for _ in range(3):
        sim.step(dt_ms=10)
    check(sim.read('D41') == 7, 'D41 = 7 (zegar, lampki, tabela)')

    # --- brak tabeli: awaryjne 1:1 tylko dla single ---
    click(sim, 'X1')
    check(ys(sim) == 1 << 1, 'bez tabeli: single X1 -> Y1 (1:1)')
    click(sim, 'X1')
    check(ys(sim) == 0, 'bez tabeli: drugi single X1 -> Y1 OFF')
    lamp(sim, 2, 1)
    check(ys(sim) == 0, 'bez tabeli: double (lampka HA) -> nic')
    lamp(sim, 1, 20)
    check(ys(sim) == 1 << 20, 'bez tabeli: single 20 (lampka HA, slowo hi) -> Y24 (strefa 20)')
    set_zones(sim, 0)

    # --- commit tabeli ---
    rows = [
        {'type': 'single', 'in': 1, 'zones': [1, 2], 'action': 'group', 'ref': 2},
        {'type': 'single', 'in': 2, 'zones': [1, 2], 'action': 'group', 'ref': 1},
        {'type': 'single', 'in': 3, 'zones': [3, 20], 'action': 'on'},
        {'type': 'double', 'in': 3, 'zones': [3, 20], 'action': 'off'},
        {'type': 'single', 'in': 4, 'zones': [4, 15, 23], 'action': 'toggle'},
        {'type': 'long', 'in': 4, 'zones': [4, 15, 23], 'action': 'off'},
        {'type': 'single', 'in': 6, 'zones': [7], 'action': 'group', 'ref': 9},   # ref poza maska
        {'type': 'triple', 'in': 23, 'zones': [0], 'action': 'toggle'},
    ]
    img = commit(sim, rows, 5, scans=200)
    check(head_ok(sim, img, 5), 'commit: naglowek (magic, ver, ~ver, suma), wiersze = obraz, D399 = 0')
    check(ys(sim) == 0, 'commit nie przelacza stref')
    # grupa: 4 kombinacje (Y1, Y2) dla X1 (ref 2): rowne -> przelacz obie; rozne -> obie := NOT ref
    for start, want in ((0b00, 0b11), (0b11, 0b00), (0b01, 0b11), (0b10, 0b00)):
        set_zones(sim, start << 1)
        click(sim, 'X1')
        check(ys(sim) == want << 1, f'grupa X1 ref Y2: start {start:02b} -> {want:02b}')
    set_zones(sim, 0b01 << 1)
    click(sim, 'X2')   # ref Y1 = ON -> obie OFF
    check(ys(sim) == 0, 'grupa X2 ref Y1: start 01 -> 00')
    set_zones(sim, 0)
    click(sim, 'X3')
    check(ys(sim) == (1 << 3 | 1 << 20), 'on: single X3 -> Y3, strefa 20')
    click(sim, 'X3')
    check(ys(sim) == (1 << 3 | 1 << 20), 'on drugi raz: bez zmian')
    lamp(sim, 2, 3)
    check(ys(sim) == 0, 'off: double 3 (lampka HA) -> strefy 3, 20 OFF')
    lamp(sim, 1, 4)
    check(ys(sim) == (1 << 4 | 1 << 15 | 1 << 23), 'toggle: strefy 4, 15, 23 (bit 15 lo, bit 7 hi)')
    lamp(sim, 4, 4)
    check(ys(sim) == 0, 'off: long 4 -> strefy 4, 15, 23 OFF')
    lamp(sim, 1, 4)
    sim.write('D%d' % VQ, 1 << 4)  # zbocze 1->0 lampki single/04 tez wykonuje wiersz
    for _ in range(3):
        sim.step(dt_ms=10)
    check(sim.bit('M%d' % vspace_m(c.VSPACE, me, 1, 4)) and ys(sim) == 0, 'oba zbocza lampki (1->0, 0->1) wykonuja wiersz')
    set_zones(sim, 1 << 9)
    lamp(sim, 1, 6)
    check(ys(sim) == 1 << 9, 'grupa z ref poza maska: ref ON -> maska OFF (Y7 zostaje 0)')
    set_zones(sim, 0)
    lamp(sim, 1, 6)
    check(ys(sim) == 1 << 7, 'grupa z ref poza maska: ref OFF -> maska ON')
    set_zones(sim, 0)
    click(sim, 'X5')
    check(ys(sim) == 0, 'wazna tabela, brak wiersza dla X5 -> nic (nie 1:1)')
    lamp(sim, 3, 23)
    check(ys(sim) == 1, 'triple 23 -> strefa 0')
    set_zones(sim, 0)

    # --- dwa wiersze w jednym skanie: X1 i X2 (grupy na Y1/Y2) kolejno ---
    sim.write('D%d' % VQ, 1 << 1 | 1 << 2)
    for _ in range(4):
        sim.step(dt_ms=10)
    check(ys(sim) == 0, 'dwa wiersze w skanie: grupa X1 (00 -> 11), potem X2 (11 -> 00), kolejno')
    sim.write('D%d' % VQ, 1 << 3 | 1 << 4)
    sim.step(dt_ms=10)
    check(ys(sim) == (1 << 3 | 1 << 20), 'pierwszy skan: tylko wiersz 3 (jeden wiersz na skan)')
    sim.step(dt_ms=10)
    check(ys(sim) == (1 << 3 | 1 << 20 | 1 << 4 | 1 << 15 | 1 << 23), 'drugi skan: wiersz 4')
    set_zones(sim, 0)

    # --- zadanie HA OFF wygrywa z wierszem w tym samym skanie ---
    sim.write('D%d' % VQ, 1 << 3)
    sim.write(REQ_OFF, 1 << 3)
    sim.step(dt_ms=10)
    check(not sim.bit(Y(3)) and sim.bit(Y(20)) and sim.read('D32') & 8 == 0,
          'wiersz ON i HA OFF w jednym skanie: Y3 = 0 juz w tym skanie, obraz D32 zgodny')
    set_zones(sim, 0)

    # --- klikniecie w skanie commitu: wiersz wg nowej tabeli ---
    rows2 = [{'type': 'single', 'in': 1, 'zones': [10], 'action': 'toggle'}]
    sim.write('D%d' % VQ, 1 << 1)
    img2 = commit(sim, rows2, 6, scans=3)
    check(ys(sim) == 1 << 1, 'klikniecie w skanie commitu: suma jeszcze niesprawdzona -> 1:1 (Y1)')
    for _ in range(200):
        sim.step(dt_ms=10)
    check(head_ok(sim, img2, 6), 'po obiegu sumy: tabela wazna')
    set_zones(sim, 0)
    lamp(sim, 1, 1)
    check(ys(sim) == 1 << 10, 'nowa tabela dziala po obiegu sumy (Y12)')
    set_zones(sim, 0)

    # --- commit z inna epoka (STOP->RUN po zapisie stagingu): odrzucony, tabela bez zmian ---
    commit(sim, [{'type': 'single', 'in': 1, 'zones': [11], 'action': 'toggle'}], 7, scans=2,
           epoch=sim.read(c.VSPACE['d_epoch_latch']) - 1)
    check(head_ok(sim, img2, 6), 'commit z inna epoka odrzucony, D593 = 0, stara tabela')
    # --- uszkodzony wiersz przy dobrym naglowku: po obiegu sumy (192 skany) 1:1 ---
    sim.write('D%d' % (TB['d_rows'] + 1), sim.read('D%d' % (TB['d_rows'] + 1)) ^ 0x10)
    for _ in range(400):   # do dwoch obiegow sumy (192 skany kazdy)
        sim.step(dt_ms=10)
    check(sim.read('D%d' % (c.TABLE['d_work'] + 21)) == 1, 'zmienione slowo wiersza: suma zla, stan D621 = 1')
    click(sim, 'X1')
    check(ys(sim) == 1 << 1, 'zla suma -> 1:1 (X1 -> Y1)')
    set_zones(sim, 0)
    sim.write('D%d' % (TB['d_rows'] + 1), sim.read('D%d' % (TB['d_rows'] + 1)) ^ 0x10)
    for _ in range(400):   # do dwoch obiegow sumy (192 skany kazdy)
        sim.step(dt_ms=10)
    click(sim, 'X1')
    check(ys(sim) == 1 << 10, 'slowo naprawione (wezel): suma dobra, tabela znow dziala')
    set_zones(sim, 0)

    # --- uszkodzony naglowek -> 1:1 ---
    sim.write('D%d' % (TB['d_head'] + 2), 0)
    click(sim, 'X1')
    check(ys(sim) == 1 << 1, 'D204 != NOT D203 -> 1:1 (X1 -> Y1)')
    set_zones(sim, 0)
    sim.write('D%d' % (TB['d_head'] + 2), ver16(6) ^ 0xFFFF)
    sim.write('D%d' % TB['d_head'], 0)
    click(sim, 'X1')
    check(ys(sim) == 1 << 1, 'zly magic -> 1:1')
    set_zones(sim, 0)

    # --- RUN z ustawionymi lampkami i tabela w latch: brak akcji, tabela dziala ---
    run = ScanSimulator(ins)
    for i, v in enumerate(img2):
        run.write('D%d' % (TB['d_rows'] + i), v)
    for k, v in enumerate((TB['magic'], ver16(6), ver16(6) ^ 0xFFFF, sum16(img2))):
        run.write('D%d' % (TB['d_head'] + k), v)
    run.write('D%d' % (TB['d_commit'] + 1), 9)         # stary commit z czasu STOP
    for b in (1, 4, 17):
        run.set_bit('M%d' % vspace_m(c.VSPACE, me, 1, b), True)
    for _ in range(5):
        run.step(dt_ms=10)
    check(run.read('D%d' % (c.TABLE['d_work'] + 21)) == 1, 'RUN: suma niesprawdzona -> stan 1 (1:1 do konca obiegu)')
    for _ in range(200):
        run.step(dt_ms=10)
    check(ys(run) == 0 and run.read('D%d' % (TB['d_commit'] + 1)) == 0 and
          run.read('D%d' % (TB['d_head'] + 1)) == ver16(6), 'RUN: lampki ustawione = baza, stary commit odrzucony')
    click(run, 'X1')
    check(ys(run) == 1 << 10, 'RUN: tabela z latch dziala (X1 -> Y12)')

    # --- PLC1: domyslne wiersze z config.py = dzisiejsze zachowanie ---
    p1 = ScanSimulator(program('PLC1', 0))
    for _ in range(3):
        p1.step(dt_ms=10)
    commit(p1, defaults('PLC1'), 1, scans=200)
    click(p1, 'X5')
    check(ys(p1) == (1 << 5 | 1 << 6), 'PLC1 domyslne: X5 grupa -> Y5, Y6')
    click(p1, 'X0')
    check(ys(p1) == (1 << 5 | 1 << 6 | 1), 'PLC1 domyslne: X0 -> Y0')
    # zgloszenie wlasciciela 2026-12-03: podwojne X21/X22 nic nie robilo (suma ADD 16 bit nie zgodna na CPU -> 1:1)
    for _ in range(400):
        p1.step(dt_ms=10)
    check(p1.read('D%d' % (c.TABLE['d_work'] + 21)) == 3, 'PLC1 domyslne: suma zgodna po obiegach (D621 = 3)')
    set_zones(p1, 0)
    for x, z in (('X21', 17), ('X22', 18)):
        for _ in range(10):
            p1.step({x: True}, dt_ms=10)
        for _ in range(15):
            p1.step({x: False}, dt_ms=10)
        click(p1, x)
        check(ys(p1) == 1 << z, 'PLC1 domyslne: podwojne %s -> Y%o' % (x, z))
        set_zones(p1, 0)
    print('WYNIK:', 'PASS' if not FAIL else 'FAIL (%d)' % len(FAIL))
    return 1 if FAIL else 0


if __name__ == '__main__':
    sys.exit(main())
