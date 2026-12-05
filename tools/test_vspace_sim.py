#!/usr/bin/env python3
"""Test wirtualnej przestrzeni M (PLC2) w symulatorze skanu toolkitu. exit 0 = PASS.

Poziom dowodu: symulator (nie CPU). Kontrakt: dokument projektowy autora.
"""
import os
import random
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'stations'))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import toolkit_wheel  # noqa: E402
toolkit_wheel.activate()
from config import (N_BUTTONS, WINDOW, LONG_PRESS, VSPACE, CMD_SEQ_REG,  # noqa: E402
                    single_zones_for, double_zones_for, long_off_zones_for)
from build_station import build_station, vspace_m, vspace_d  # noqa: E402
from fx3u.bytecode import Instruction  # noqa: E402
from fx3u.experimental_codec import assemble  # noqa: E402
from fx3u.sim import ScanSimulator  # noqa: E402

ME = 1  # PLC2
FAIL = []


def check(cond, msg):
    print(('PASS ' if cond else 'FAIL ') + msg)
    if not cond:
        FAIL.append(msg)


def program(vs):
    prog, _ = build_station('PLC2', N_BUTTONS, WINDOW, LONG_PRESS, single_zones_for, double_zones_for,
                            long_off_zones_for, vspace=vs)
    return [Instruction(m, tuple(ops)) for (m, *ops) in prog.code]


def Y(z):
    return 'Y%o' % z


def click(sim, x, hold_ms):
    for _ in range(hold_ms // 10):
        sim.step({x: True}, dt_ms=10)
    for _ in range(80):
        sim.step({x: False}, dt_ms=10)


def main():
    full = program(dict(VSPACE, station=ME))
    data, _ = assemble(full)
    print(f'program: {len(full)} instrukcji, {len(data) // 2} krokow (ze skrzynka zegara)')
    check(len(data) // 2 <= 8000, 'kroki <= 8000 (D8002=8)')
    twr = [i for i, x in enumerate(full) if x.mnemonic == 'TWR']
    check(len(twr) == 1 and full[twr[0] - 1].mnemonic == 'LD=' and full[twr[0]].operands == ('D80',),
          'skrzynka zegara: LD= D87 K1 -> TWR D80')
    vs = dict(VSPACE, station=ME)
    ins = full
    clk = ScanSimulator(full)
    for i, v in enumerate((2026, 12, 2, 18, 22, 58, 3)):
        clk.write('D%d' % (80 + i), v)
    clk.write('D87', 1)
    clk.step(dt_ms=10)  # pierwszy skan: M8002 zeruje D87, brak TWR
    check(clk.read('D87') == 0 and clk.read('D8018') == 0, 'M8002 zeruje zadanie zegara')
    clk.write('D87', 1)
    clk.step(dt_ms=10)
    check([clk.read('D%d' % d) for d in range(8013, 8020)] == [58, 22, 18, 2, 12, 2026, 3] and clk.read('D87') == 0,
          'zadanie zegara: TWR ustawia D8013..D8019, program kasuje D87')
    st = vs['d_status']
    REQ_ON, REQ_ON_HI, REQ_OFF, REQ_OFF_HI = ('D%d' % (st + 12 + k) for k in range(4))
    sim = ScanSimulator(ins)
    sim.write(REQ_ON, 1 << 1)  # zadanie zapisane w STOP nie moze wlaczyc strefy po RUN
    sim.write(vs['d_epoch_latch'], 7)
    for _ in range(3):
        sim.step(dt_ms=10)
    check(not sim.bit(Y(1)) and sim.read(REQ_ON) == 0, 'M8002: stare zadanie ON z czasu STOP odrzucone')
    check(sim.read('D%d' % (st + 11)) == vs['signature'], 'sygnatura programu w D35')
    check(sim.read('D%d' % (st + 17)) == 3, 'mozliwosci programu w D41 (bit0 zegar, bit1 lampki)')
    check(sim.read(vs['d_epoch_latch']) == 8 and sim.read('D%d' % (st + 10)) == 8, 'epoka +1 po RUN, kopia D34')

    click(sim, 'X2', 100)
    m = vspace_m(vs, ME, 1, 2)
    check(sim.bit(Y(2)) and sim.bit('M%d' % m), 'SINGLE X2: Y2=1 i lampka wirtualna single/02')
    check(sim.read('D%d' % vspace_d(vs, ME, 1)) & (1 << 2), 'eksport: bit 2 w D(single) PLC2')
    for _ in range(10):  # double: dwa klikniecia w oknie
        sim.step({'X3': True}, dt_ms=10)
    for _ in range(10):
        sim.step({'X3': False}, dt_ms=10)
    for _ in range(10):
        sim.step({'X3': True}, dt_ms=10)
    for _ in range(80):
        sim.step({'X3': False}, dt_ms=10)
    check(sim.bit('M%d' % vspace_m(vs, ME, 2, 3)), 'DOUBLE X3: lampka wirtualna double/03')
    check(sim.read('D%d' % vspace_d(vs, ME, 2)) & (1 << 3), 'eksport: bit 3 w D(double)')
    # skrzynka lampek wirtualnych D88..D95: HA przelacza lampke bez klikniecia, Y bez zmian
    y_before = [sim.bit(Y(i)) for i in range(24)]
    vq = vs['d_vreq']
    sim.write('D%d' % (vq + 2), 1 << 5)            # double, przycisk 5 (slowo lo)
    sim.write('D%d' % (vq + 7), 1 << (20 - 16))    # long, przycisk 20 (slowo hi)
    sim.step(dt_ms=10)
    check(sim.bit('M%d' % vspace_m(vs, ME, 2, 5)) and sim.bit('M%d' % vspace_m(vs, ME, 4, 20)),
          'skrzynka lampek: double/05 i long/20 wlaczone')
    check(sim.read('D%d' % (vq + 2)) == 0 and sim.read('D%d' % (vq + 7)) == 0, 'skrzynka lampek wyzerowana po skanie')
    sim.step(dt_ms=10)
    check(sim.bit('M%d' % vspace_m(vs, ME, 2, 5)), 'lampka zostaje (jedno przelaczenie na zadanie)')
    sim.write('D%d' % (vq + 2), 1 << 5)
    sim.step(dt_ms=10)
    check(not sim.bit('M%d' % vspace_m(vs, ME, 2, 5)), 'drugie zadanie gasi lampke')
    check([sim.bit(Y(i)) for i in range(24)] == y_before, 'skrzynka lampek nie rusza Y')
    sim.write('D%d' % (vq + 7), 1 << 4)
    sim.step(dt_ms=10)
    click(sim, 'X4', 2500)
    check(sim.bit('M%d' % vspace_m(vs, ME, 4, 4)), 'LONG X4: lampka wirtualna long/04')
    check(sim.read('D%d' % vspace_d(vs, ME, 4)) & (1 << 4), 'eksport: bit 4 w D(long)')

    sim.write(REQ_ON, 1 << 5)
    sim.step(dt_ms=10)
    sim.step(dt_ms=10)
    check(sim.bit(Y(5)) and sim.read(REQ_ON) == 0, 'zadanie ON strefa 05: Y5=1, D36=0')
    sim.write(REQ_ON, 1 << 5)
    sim.step(dt_ms=10)
    check(sim.bit(Y(5)), 'ON drugi raz: Y5 nadal 1 (idempotentne)')
    click(sim, 'X5', 100)
    check(not sim.bit(Y(5)), 'lokalne SINGLE po zdalnym ON: Y5=0 (wspolny bit stanu)')
    sim.write(REQ_ON_HI, 1 << 4)
    sim.step(dt_ms=10)
    sim.step(dt_ms=10)
    check(sim.bit(Y(20)), 'ON strefa 20 (D37 bit 4) -> Y24')
    sim.write(REQ_OFF_HI, 1 << 4)
    sim.step(dt_ms=10)
    sim.step(dt_ms=10)
    check(not sim.bit(Y(20)) and sim.read(REQ_OFF_HI) == 0, 'OFF strefa 20: Y24=0, D39=0')
    sim.write(REQ_ON, 1 << 7)
    sim.write(REQ_OFF, 1 << 7)
    sim.step(dt_ms=10)
    sim.step(dt_ms=10)
    check(not sim.bit(Y(7)), 'ON i OFF w jednym skanie: OFF wygrywa')
    check(sim.read('D%d' % (st + 16)) == 5, 'licznik przyjetych zadan D40 = 5')
    yimg = sim.read('D%d' % (st + 8)) | (sim.read('D%d' % (st + 9)) << 16)
    ywant = sum(int(sim.bit(Y(z))) << z for z in range(N_BUTTONS))
    check(yimg == ywant, 'obraz Y w D32..D33 = stan Y')

    d0 = vspace_d(vs, 0, 1)
    sim.write('D%d' % d0, 0x00A5)
    sim.step(dt_ms=10)
    got = sum(int(sim.bit('M%d' % (vspace_m(vs, 0, 1, 0) + i))) << i for i in range(16))
    check(got == 0x00A5 and sim.read('D%d' % d0) == 0x00A5, 'kopia bloku PLC1 z D48 do M512..')
    own = vspace_d(vs, ME, 1)
    before = sim.read('D%d' % own)
    sim.write('D%d' % own, 0xFFFF)
    sim.step(dt_ms=10)
    check(sim.read('D%d' % own) == before, 'wlasny obraz nadpisany przez ESP -> PLC przywraca z M')

    # regresja: bez zadan Y identyczne jak program bez vspace (losowe X0..X5, 4000 skanow)
    base = ScanSimulator(program(None))
    new = ScanSimulator(ins)
    rnd = random.Random(7)
    state = {('X%d' % i): False for i in range(6)}
    diff = 0
    for k in range(4000):
        if rnd.random() < 0.05:
            x = 'X%d' % rnd.randrange(6)
            state[x] = not state[x]
        base.step(dict(state), dt_ms=10)
        new.step(dict(state), dt_ms=10)
        diff += any(base.bit(Y(z)) != new.bit(Y(z)) for z in range(N_BUTTONS))
    check(diff == 0, f'regresja Y wobec programu bez vspace: {diff} roznych skanow')
    check(base.read(CMD_SEQ_REG) == new.read(CMD_SEQ_REG) > 0, 'regresja: ten sam licznik komend D100')
    print('WYNIK:', 'FAIL' if FAIL else 'PASS')
    return 1 if FAIL else 0


if __name__ == '__main__':
    sys.exit(main())
