#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Faza 1: program jednej stacji FX3U — N przyciskow (X) -> N stref (Y),
w pelni lokalnie (bez sieci N:N/Computer Link).

Kazdy przycisk: in_remap (X -> M posredni) + click_button (klasyfikator
pojedyncze/podwojne/potrojne/dlugie). Wpiecie (decyzje uzytkownika
2026-07-11, patrz dokument projektowy autora):
  SINGLE -> toggle skonfigurowanych stref (domyslnie: wlasna).
  DOUBLE -> toggle INNYCH stref niz SINGLE (np. wspolna/sasiednia) — puste
            domyslnie, czeka na realna mape.
  TRIPLE -> wolny bit (M), celowo niepodpiety — przeznaczenie nieustalone.
  LONG (2s) -> force_off (bezwarunkowe wylaczenie) skonfigurowanej LISTY
            stref, bo stacja obsluguje rozne mieszkania — nie wszystkie 24
            na raz, tylko wybrany zestaw per przycisk.

Uzywa DSL z pakietu fx3u (przypiety wheel fx3u-toolkit: fx3u.dsl.fx_dsl).
"""
import os
import sys

import toolkit_wheel  # noqa: E402
toolkit_wheel.activate()
from fx3u.dsl.fx_dsl import Prog  # noqa: E402

# Budzet urzadzen na przycisk (musi miescic alokacje click_button: btn + 8 M
# pomocniczych = 9, wiec 10 z zapasem; 2xT; 1xD).
M_PER_BUTTON = 10
T_PER_BUTTON = 2
D_PER_BUTTON = 1


def fx_addr(prefix, index):
    """Adresacja X/Y FX3U: grupy po 8 punktow, numeracja 'oktalna' (X000-007,
    X010-017, X020-027, ...) — tu odtworzona arytmetyka dziesietna daje ten
    sam zapis, bo pos zawsze miesci sie w 0-7."""
    group, pos = divmod(index, 8)
    return '%s%03d' % (prefix, group * 10 + pos)


# D8120 = Format 1, Dedicated Protocol (Computer Link), suma kontrolna ON —
# wartosc wprost z przykladu w manualu (manual Mitsubishi FX, rozdz. 6/7:
# "D8120 = H6080"). Dekoduje sie na 9600 bps / 7 data bits / brak parzystosci
# / 1 stop bit. EKSPERYMENTALNE: ten sam
# port sluzy do programowania przez GX Works2, nie ma 100% pewnosci ze
# ustawienie to nie zablokuje polaczenia z GX Works2. Test na sprzecie z
# mozliwoscia odzyskania (git ma poprzedni, dzialajacy program).
COMPUTER_LINK_D8120 = 'H6080'


def _add_computer_link_init(p, station_number):
    """M8002 (initial pulse) -> MOV D8120 (format) + MOV D8121 (nr stacji).
    Patrz COMPUTER_LINK_D8120 wyzej i manual komunikacji Mitsubishi FX, rozdz. Computer Link (klient PC)."""
    p.dev('m8002', 'M8002', 'Initial pulse (system)')
    p.dev('d8120', 'D8120', 'Format komunikacji (EXP.)')
    p.dev('d8121', 'D8121', 'Station No. (Computer Link)')
    p.LD('m8002').MOV(COMPUTER_LINK_D8120, 'd8120')
    p.LD('m8002').MOV('H%04X' % station_number, 'd8121')


class _ZoneGuard:
    """Pilnuje, zeby zadna strefa nie miala dwoch wlascicieli W OBREBIE TEGO
    SAMEGO TYPU CEWKI: SINGLE i DOUBLE dziela namespace 'toggle', bo obie
    kompiluja sie do toggle() (cewka OUT) — dwie niezalezne cewki OUT na tym
    samym Y to prawdziwy double-coil, wiec kolizja MIEDZY SINGLE i DOUBLE tez
    musi byc wykrywana, nie tylko w obrebie jednej z nich. LONG_OFF ma osobny
    namespace, bo force_off() to RST — idempotentny, bezpiecznie wspoldzieli
    strefe z toggle() (np. SINGLE lokalne + LONG grupowe na tym samym Y)."""

    def __init__(self):
        self._claimed = {'toggle': {}, 'long_off': {}}

    def claim(self, kind, y_name, prog_name, button_index):
        owners = self._claimed[kind]
        if y_name in owners:
            raise ValueError(
                'Kolizja mapowania (%s): strefa %s (stacja %s) juz przypisana '
                'przyciskowi %02d, proba ponownego przypisania przez przycisk %02d '
                '— popraw *_ZONE_OVERRIDES w stations/config.py'
                % (kind, y_name, prog_name, owners[y_name], button_index))
        owners[y_name] = button_index


def _add_command_diag(p, all_cmds, cmd_seq_reg, cmd_last_reg):
    """Read-only diagnostyka komend dla panelu web.

    Bity KOMENDA klasyfikatora (single/double/triple/long) to impulsy PLS —
    aktywne 1 skan PLC, wiec niemozliwe do zlapania pollingiem po porcie 9600.
    Tu na KAZDA komende dowolnego przycisku: INC licznika (`cmd_seq_reg`) +
    MOV spakowanego kodu `przycisk*10 + typ` (1=single, 2=double, 3=triple,
    4=long) do `cmd_last_reg`. Panel: wzrost licznika = nowe zdarzenie, dekoduje
    ostatnia komende na (przycisk, typ). Bez zapisu do PLC — panel tylko czyta
    te dwa rejestry (patrz stations/config.py: KONTRAKT, i webapp/app.py).

    `all_cmds` = [(button_index, cmds_dict), ...] zebrane w petli build_station,
    gdzie cmds_dict to zwrot p.click_button (device'y bitow komend)."""
    codes = [('single', 1), ('double', 2), ('triple', 3), ('long', 4)]
    with p.module('cmddiag'):
        p.dev('cmd_seq', cmd_seq_reg, 'DIAG licznik komend')
        p.dev('cmd_last', cmd_last_reg, 'DIAG ost.komenda btn*10+typ')
        for i, cmds in all_cmds:
            for key, code in codes:
                bit = cmds[key]
                p.LD(bit).INC('cmd_seq')                       # +1 licznika komend
                p.LD(bit).MOV('K%d' % (i * 10 + code), 'cmd_last')  # spakowany kod


CLICK_TYPES = ('single', 'double', 'triple', 'long')  # typ t = indeks + 1


def vspace_m(vs, station, t, button):
    """Lampka wirtualna (stacja, typ 1..4, przycisk) -> numer M."""
    return vs['m_base'] + vs['m_station'] * station + 32 * (t - 1) + button


def vspace_d(vs, station, t):
    """Pierwsze z 2 slow D obrazu bloku (stacja, typ): wlasny blok w stalym oknie d_own,
    cudze bloki w d_copy + 8*stacja (jeden odczyt okna statusu)."""
    if station == vs['station']:
        return vs['d_own'] + 2 * (t - 1)
    return vs['d_copy'] + 8 * station + 2 * (t - 1)


def _add_vspace_sync(p, vs, n_zones, zones, y_names=None):
    """Okno statusu (obraz bloku, obraz Y, epoka, sygnatura), zadania ON/OFF z ESP/HA na bitach
    stanu stref (po toggle), kopie cudzych blokow. Formy: LD M8000/M8002, MOV, INC, LD<>/OR<>, SET/RST."""
    me = vs['station']
    st = vs['d_status']
    D = lambda k: 'D%d' % (st + k)  # noqa: E731
    with p.module('vsync', M=vs['m_req']):
        p.dev('m8000', 'M8000', 'RUN monitor (system)')
        p.dev('m8002', 'M8002', 'Initial pulse (system)')
        p.dev('epoch', vs['d_epoch_latch'], 'VSYNC epoka RUN (latch)')
        p.dev('st_y0', D(8), 'VSYNC obraz Y0-Y17')
        p.dev('st_y1', D(9), 'VSYNC obraz Y20-Y27')
        p.dev('st_ep', D(10), 'VSYNC epoka (kopia)')
        p.dev('st_sig', D(11), 'VSYNC sygnatura programu')
        names = ('req_on', 'req_on_hi', 'req_off', 'req_off_hi')
        texts = ('ZADANIE ON str 0-15 (ESP)', 'ZADANIE ON str 16-23 (ESP)',
                 'ZADANIE OFF str 0-15 (ESP)', 'ZADANIE OFF str 16-23 (ESP)')
        for k, (n, t) in enumerate(zip(names, texts)):
            p.dev(n, D(12 + k), t)
        p.dev('req_cnt', D(16), 'VSYNC licznik przyjetych zadan')
        on0 = vs['m_req'][0]
        off0 = on0 + 32
        for z in range(n_zones):
            p.dev('rq_on_%02d' % z, 'M%d' % (on0 + z), 'ZDALNIE ON strefa %02d' % z)
            p.dev('rq_off_%02d' % z, 'M%d' % (off0 + z), 'ZDALNIE OFF strefa %02d' % z)
        # po RUN zadne stare zadanie; nowa epoka (D latch) mowi ESP "nowa baza"
        p.LD('m8002').INC('epoch')
        for n in names:
            p.LD('m8002').MOV('K0', n)
        p.LDne('req_on', 'K0').ORne('req_on_hi', 'K0').ORne('req_off', 'K0').ORne('req_off_hi', 'K0') \
            .INC('req_cnt')
        p.LD('m8000').MOV('req_on', 'K4M%d' % on0)
        p.LD('m8000').MOV('req_on_hi', 'K4M%d' % (on0 + 16))
        p.LD('m8000').MOV('req_off', 'K4M%d' % off0)
        p.LD('m8000').MOV('req_off_hi', 'K4M%d' % (off0 + 16))
        for z in range(n_zones):  # OFF po ON: przy obu w jednym skanie wygrywa OFF
            p.LD('rq_on_%02d' % z).SET(zones[z])
            p.LD('rq_off_%02d' % z).RST(zones[z])
        for n in names:
            p.LD('m8000').MOV('K0', n)
        if y_names:  # Y po zadaniach HA, wiec OFF z HA nie daje impulsu ON na wyjsciu
            for z in range(n_zones):
                p.LD(zones[z]).OUT(y_names[z])
        for s_ in range(vs['n_stations']):
            for t in range(1, 5):
                for half in range(2):
                    m = 'K4M%d' % (vspace_m(vs, s_, t, 0) + 16 * half)
                    d = 'D%d' % (vspace_d(vs, s_, t) + half)
                    if s_ == me:
                        p.LD('m8000').MOV(m, d)      # eksport wlasnego bloku
                    else:
                        p.LD('m8000').MOV(d, m)      # kopia cudzego bloku z ESP
        p.LD('m8000').MOV('K4Y0', 'st_y0')
        p.LD('m8000').MOV('K2Y20', 'st_y1')
        p.LD('m8000').MOV('epoch', 'st_ep')
        p.LD('m8000').MOV('K%d' % vs['signature'], 'st_sig')  # STOP zeruje: ESP wie, ze program nie dziala
        # bit0 tylko gdy skrzynka zegara jest pod D80 (firmware FL_D_CLOCK)
        assert vs.get('d_clock') in (None, 80), 'firmware zna tylko skrzynke zegara D80'
        assert vs.get('d_vreq') in (None, 88), 'firmware zna tylko skrzynke lampek D88'
        caps = (1 if vs.get('d_clock') == 80 else 0) | (2 if vs.get('d_vreq') == 88 else 0) | \
            (4 if vs.get('table') else 0)
        p.dev('st_caps', D(17), 'MOZLIWOSCI b0zegar b1lamp b2tab')
        p.LD('m8000').MOV('K%d' % caps, 'st_caps')
    if vs.get('d_clock') is not None:  # skrzynka zegara: wezel pisze czas NTP i zadanie, PLC wykonuje TWR
        c0 = vs['d_clock']
        with p.module('clock'):
            p.dev('clk_time', 'D%d' % c0, 'ZEGAR rok (TWR D%d..D%d)' % (c0, c0 + 6))
            p.dev('clk_req', 'D%d' % (c0 + 7), 'ZEGAR zadanie 1 = ustaw')
            p.LD('m8002').MOV('K0', 'clk_req')
            p.LDeq('clk_req', 'K1').i('TWR', 'clk_time')
            p.LDeq('clk_req', 'K1').MOV('K0', 'clk_req')


# Wlasciciel 2026-12-03: komentarze urzadzen krotkie, zeby zmiescily sie w PLC (obszar komentarzy w parametrach).
# [HIP] limit FX3U = 16 znakow na komentarz urzadzenia (sprawdzic przy zapisie komentarzy do PLC).
COMMENT_MAX = 16
_TYPE_SHORT = {'single': 't1', 'double': 't2', 'triple': 't3', 'long': 't4', 'pojedyncze': 'Kl1', 'podwojne': 'Kl2',
               'potrojne+': 'Kl3', 'dlugie': 'KlDl'}
_SHORT = [  # (wzorzec, zamiana) — kolejnosc ma znaczenie
    (r'^Przycisk (\d+) \(fizyczny wejscie\)$', r'Przycisk \1'),
    (r'^Przycisk (\d+) \(posredni\)$', r'Przycisk \1 pos'),
    (r'^Strefa (\d+) \(placeholder\)$', r'Strefa \1 wyj'),
    (r'^STAN strefy (\d+) \(-> Y\)$', r'Stan strefy \1'),
    (r'^KOMENDA (\S+) btn(\d+)$', lambda m: '%s btn%s' % (_TYPE_SHORT[m.group(1)], m.group(2))),
    (r'^VIRT st(\d) (\w+) btn(\d+)$', lambda m: 'V s%s %s b%s' % (m.group(1), _TYPE_SHORT[m.group(2)], m.group(3))),
    (r'^aktywne liczenie btn(\d+)$', r'Liczy btn\1'),
    (r'^dlugie juz odpalone btn(\d+)$', r'DlugOdp btn\1'),
    (r'^finalizacja liczenia btn(\d+)$', r'Final btn\1'),
    (r'^licznik klikniec btn(\d+)$', r'LiczKl btn\1'),
    (r'^prog dlugiego btn(\d+)$', r'ProgDl btn\1'),
    (r'^ZDALNIE (ON|OFF) strefa (\d+)$', r'HA \1 str \2'),
    (r'^ZDALNIE przelacz t(\d) b(\d+)$', r'HA prz t\1 b\2'),
    (r'^LAMPKA WIRT zadanie typ(\d) (lo|hi)$', r'HA lamp t\1 \2'),
    (r'^ZADANIE (ON|OFF) str (\d+-\d+) \(ESP\)$', r'Zad \1 \2'),
    (r'^Initial pulse \(system\)$', 'Impuls startu'),
    (r'^RUN monitor \(system\)$', 'RUN'),
    (r'^VSYNC epoka RUN \(latch\)$', 'Epoka RUN'),
    (r'^VSYNC epoka \(kopia\)$', 'Epoka kopia'),
    (r'^VSYNC licznik przyjetych zadan$', 'Licznik zadan'),
    (r'^VSYNC obraz (Y\d+-Y\d+)$', r'Obraz \1'),
    (r'^VSYNC sygnatura programu$', 'Sygnatura'),
    (r'^MOZLIWOSCI .*$', 'Mozliwosci D41'),
    (r'^DIAG licznik komend$', 'DIAG licz kom'),
    (r'^DIAG ost\.komenda.*$', 'DIAG ost kom'),
    (r'^ZEGAR rok .*$', 'Zegar rok TWR'),
    (r'^ZEGAR zadanie .*$', 'Zegar zadanie'),
    (r'^GRUPA (\d+) (wlacz|wylacz)$', r'Grupa \1 \2'),
]


def short_comment(text):
    """Komentarz urzadzenia <= COMMENT_MAX znakow: wzorzec z _SHORT, inaczej obciecie."""
    import re
    for pat, rep in _SHORT:
        if re.match(pat, text):
            text = re.sub(pat, rep, text)
            break
    return text[:COMMENT_MAX]


def _short_comments(p):
    for name, (dev, cm, *rest) in list(p.meta.items()):
        if cm and len(cm) > COMMENT_MAX:
            p.meta[name] = (dev, short_comment(cm), *rest)


def _hx(v):
    return 'H%X' % v


def _add_table(p, vs, n_zones, zt):
    """Wariant C: powiazania wlasnej stacji jako
    dane w D. Kolejnosc w skanie: commit (D593 -> kopia stagingu), waznosc naglowka, wykrycie zmian lampek v
    (pend |= v XOR v_prev), wybor JEDNEGO wiersza (pierwszy z pend), akcja na bitach stref M364+.
    Zly naglowek: wiersze single = 1:1 (przelacz wlasna strefe), inne nic. Formy: LD/AND/ANI/OR/ORB/ANB/
    MPS/MRD/MPP, SET/RST/OUT, MOV (K, D, K4M, K2M), WXOR/WOR/WAND D D D, BMOV, LD=/AND=/LD<>."""
    tb = vs['table']
    me, d_rows, d_head, d_st = vs['station'], tb['d_rows'], tb['d_head'], tb['d_stage']
    d_cmt = tb['d_commit']               # D592 suma, D593 wersja, D594 epoka (commit)
    w = tb['d_work']                     # D600.. robocze, D608.. v_prev, D616.. stale i suma
    vm0 = vs['m_base'] + vs['m_station'] * me
    p0 = tb['m_pend']
    f0 = tb['m_flags']
    a0 = tb['m_act']
    zs = vs['m_zone']
    with p.module('table', M=(p0, p0 + 127)):
        p.dev('m8000', 'M8000', 'RUN monitor (system)')
        p.dev('m8002', 'M8002', 'Initial pulse (system)')
        D = lambda k: 'D%d' % (w + k)  # noqa: E731
        names = {'cl': (0, 'TBL wiersz lo'), 'ch': (1, 'TBL wiersz hi'), 'zl': (2, 'TBL strefy lo'),
                 'zh': (3, 'TBL strefy hi'), 'tmp': (4, 'TBL robocze'), 'chm': (5, 'TBL maska hi'),
                 'k255': (6, 'TBL stala 255'), 'kref': (7, 'TBL stala ref'), 'kffff': (16, 'TBL stala FFFF'),
                 'dv': (17, 'TBL obraz v'), 'dx': (18, 'TBL zmiana v'), 'dp': (19, 'TBL pend'),
                 'tstat': (21, 'TBL stan b0h b1s'), 'acc': (22, 'TBL suma 32b'), 'acch': (23, 'TBL suma 32b h'),
                 'w32': (24, 'TBL slowo 32b'), 'w32h': (25, 'TBL slowo 32b h')}
        for n, (k, c) in names.items():
            p.dev(n, D(k), c)
        for k in range(8):
            p.dev('vprev%d' % k, D(8 + k), 'TBL v_prev %d' % k)
        for n, k, c in (('found', 0, 'TBL wybrany'), ('tbl_ok', 1, 'TBL naglowek ok'), ('refon', 2, 'TBL ref ON'),
                        ('dtog', 3, 'TBL przelacz'), ('don', 4, 'TBL wlacz'), ('doff', 5, 'TBL wylacz'),
                        ('head_ok', 6, 'TBL naglowek'), ('sum_ok', 7, 'TBL suma ok')):
            p.dev(n, 'M%d' % (f0 + k), c)
        a8, a9 = 'M%d' % (a0 + 8), 'M%d' % (a0 + 9)
        p.dev('a8', a8, 'TBL akcja b0')
        p.dev('a9', a9, 'TBL akcja b1')
        hd = lambda k: 'D%d' % (d_head + k)  # noqa: E731
        vword = lambda k: 'K4M%d' % (vm0 + 16 * k)   # k = 2*(t-1) + polowa  # noqa: E731
        pword = lambda k: 'K4M%d' % (p0 + 16 * k)    # noqa: E731
        pbit = lambda r: 'M%d' % (p0 + 32 * (r // 24) + r % 24)  # noqa: E731

        # stale i start: po RUN brak akcji (v_prev := v, pend := 0), brak starego commitu
        p.LD('m8000').MOV('K255', 'k255').MOV(_hx(0x7C00), 'kref').MOV('K-1', 'kffff')
        c = 'D%d' % (d_cmt + 1)
        p.LD('m8002').MOV('K0', c).RST('sum_ok').i('DMOV', 'K0', 'acc').MOV('K0', 'Z0')
        for k in range(8):
            p.LD('m8002').MOV(vword(k), 'vprev%d' % k).MOV('K0', pword(k))
        # commit tylko w tej samej epoce RUN co zapis stagingu; naglowek niewazny ->
        # kopia -> naglowek; pend/v_prev bez zmian; nowa suma krocząca od zera
        p.i('LD<>', c, 'K0').i('AND=', 'D%d' % (d_cmt + 2), vs['d_epoch_latch']).MOV('K0', hd(0)) \
            .i('BMOV', 'D%d' % d_st, 'D%d' % d_rows, 'K%d' % (2 * tb['n_rows'])) \
            .MOV(c, hd(1)).i('WXOR', c, 'kffff', hd(2)).MOV('D%d' % d_cmt, hd(3)) \
            .MOV('K%d' % tb['magic'], hd(0)).RST('sum_ok').i('DMOV', 'K0', 'acc').MOV('K0', 'Z0')
        # nowa tabela dziala dopiero po obiegu sumy (ok. 0,3 s 1:1), nie od razu
        p.i('LD<>', c, 'K0').MOV('K0', c)   # inna epoka: commit odrzucony, wezel powtorzy transakcje
        # suma krocząca: jedno slowo na skan, pelny obieg 192 skany
        # 32 bity: 16-bitowy ADD w CPU nie zawija modulo 65536 (przepelnienie -> M8022 i inna wartosc; PLC1
        # 2026-12-03: suma nigdy zgodna, tabela w 1:1). Slowo rozszerzone zerami, DADD, porownanie mlodszego slowa.
        p.LD('m8000').MOV('D%dZ0' % d_rows, 'w32').MOV('K0', 'w32h').i('DADD', 'w32', 'acc', 'acc').i('INC', 'Z0')
        p.i('LD>=', 'Z0', 'K%d' % (2 * tb['n_rows'])).MPS().i('AND=', 'acc', hd(3)).SET('sum_ok').i('MRD') \
            .i('AND<>', 'acc', hd(3)).RST('sum_ok').i('MPP').i('DMOV', 'K0', 'acc').MOV('K0', 'Z0')
        # waznosc naglowka
        p.LD('m8000').i('WXOR', hd(1), hd(2), 'tmp')
        p.i('LD=', hd(0), 'K%d' % tb['magic']).i('AND=', 'tmp', 'K-1').OUT('head_ok')
        p.LD('head_ok').AND('sum_ok').OUT('tbl_ok')
        p.LD('m8000').MOV('K0', 'tstat')
        p.LD('head_ok').MOV('K1', 'tstat')
        p.LD('tbl_ok').MOV('K3', 'tstat')
        # wykrycie zmian v
        for k in range(8):
            p.LD('m8000').MOV(vword(k), 'dv').i('WXOR', 'dv', 'vprev%d' % k, 'dx').MOV('dv', 'vprev%d' % k) \
                .MOV(pword(k), 'dp').i('WOR', 'dp', 'dx', 'dp').MOV('dp', pword(k))
        # wybor jednego wiersza
        p.LD('m8000').RST('found').MOV('K0', 'cl').MOV('K0', 'ch')
        for r in range(tb['n_rows']):
            t, b = r // 24 + 1, r % 24
            p.LD(pbit(r)).ANI('found').i('MPS').AND('tbl_ok') \
                .MOV('D%d' % (d_rows + 2 * r), 'cl').MOV('D%d' % (d_rows + 2 * r + 1), 'ch')
            if t == 1 and b < n_zones:   # awaryjne 1:1: przelacz wlasna strefe
                p.i('MRD').ANI('tbl_ok').MOV(_hx(1 << b if b < 16 else 0), 'cl') \
                    .MOV(_hx(1 << (b - 16) if b >= 16 else 0), 'ch')
            p.i('MPP').SET('found').RST(pbit(r))
        # akcja (raz na skan)
        p.LD('found').MOV('ch', 'K4M%d' % a0).i('WAND', 'ch', 'k255', 'chm').MOV('K4M%d' % zs, 'zl') \
            .MOV('K4M%d' % (zs + 16), 'zh').i('WAND', 'ch', 'kref', 'tmp').RST('refon')
        for z in range(n_zones):
            p.i('LD=', 'tmp', 'K%d' % (z << 10)).AND(zt[z]).SET('refon')
        p.LD('found').ANI(a8).ANI(a9).OUT('dtog')
        p.LD('found').AND(a8).i('LDI', a9).i('ORI', 'refon').i('ANB').OUT('don')
        p.LD('found').AND(a9).i('LDI', a8).OR('refon').i('ANB').OUT('doff')
        p.LD('dtog').i('WXOR', 'zl', 'cl', 'zl').i('WXOR', 'zh', 'chm', 'zh')
        p.LD('don').i('WOR', 'zl', 'cl', 'zl').i('WOR', 'zh', 'chm', 'zh')
        p.LD('doff').i('WOR', 'zl', 'cl', 'zl').i('WXOR', 'zl', 'cl', 'zl') \
            .i('WOR', 'zh', 'chm', 'zh').i('WXOR', 'zh', 'chm', 'zh')
        p.LD('found').MOV('zl', 'K4M%d' % zs).MOV('zh', 'K2M%d' % (zs + 16))


def build_station(prog_name, n_buttons, window, long_press,
                   single_zones_for, double_zones_for, long_off_zones_for,
                   station_number=None, auto_off_hours_for=None,
                   enable_cmd_diag=True, cmd_seq_reg='D100', cmd_last_reg='D101',
                   vspace=None, group_single_for=None):
    """Zwraca (Prog, [nazwy symboli stref y00..]) dla jednej stacji.

    `*_zones_for(prog_name, button_index) -> [zone_index, ...]` okreslaja,
    ktore strefy obsluguje kazda komenda danego przycisku — patrz
    stations/config.py i docstring modulu.

    `station_number` (0-15) — jesli podany, dolacza EKSPERYMENTALNA
    inicjalizacje Computer Link (patrz _add_computer_link_init wyzej i
    dokument projektowy autora). None = bez zmian w D8120
    (Faza 1 czysto lokalna, jak dotychczas).

    `auto_off_hours_for(prog_name, zone_index) -> godziny albo None` —
    opcjonalne automatyczne wylaczenie strefy po N godzinach ciaglego
    wlaczenia (patrz auto_off() w fx3u.dsl). Dziala niezaleznie od PC.

    `enable_cmd_diag` / `cmd_seq_reg` / `cmd_last_reg` — read-only diagnostyka
    komend dla panelu web (patrz _add_command_diag i stations/config.py:
    KONTRAKT). Domyslnie wlaczona; dwa rejestry D latchuja ostatnia wykryta
    komende, ktora panel odpytuje bez zapisu do PLC.
    """
    p = Prog()
    if station_number is not None:
        _add_computer_link_init(p, station_number)
    x_names = ['x%02d' % i for i in range(n_buttons)]
    y_names = ['y%02d' % i for i in range(n_buttons)]
    for i in range(n_buttons):
        p.dev(x_names[i], fx_addr('X', i), 'Przycisk %02d (fizyczny wejscie)' % i)
        p.dev(y_names[i], fx_addr('Y', i), 'Strefa %02d (placeholder)' % i)


    # Decyzja (wlasciciel 2026-12-02): z vspace strefa ma bit stanu M; przyciski i zadania ESP/HA
    # robia na nim toggle/SET/RST, a wyjscie Y jest tylko powiazane: LD M_strefa OUT Y.
    zt = y_names
    if vspace is not None:
        z0 = vspace['m_zone']
        zt = ['zs%02d' % z for z in range(n_buttons)]
        for z in range(n_buttons):
            p.dev(zt[z], 'M%d' % (z0 + z), 'STAN strefy %02d (-> Y)' % z)

    guard = _ZoneGuard()
    all_cmds = []
    for i in range(n_buttons):
        btn_name = 'btn%02d' % i
        m_base, t_base, d_base = i * M_PER_BUTTON, i * T_PER_BUTTON, i * D_PER_BUTTON
        with p.module(btn_name,
                      M=(m_base, m_base + M_PER_BUTTON - 1),
                      T=(t_base, t_base + T_PER_BUTTON - 1),
                      D=(d_base, d_base + D_PER_BUTTON - 1)):
            p.alloc(btn_name, 'M', 'Przycisk %02d (posredni)' % i)
            p.in_remap(btn_name, x_names[i])
            cmds = p.click_button(btn_name, win=window, long_press=long_press)
            all_cmds.append((i, cmds))

            if vspace is not None and vspace.get('table'):
                continue  # wariant C: przypisania sa danymi w tabeli D206.. (modul table)
            for z in single_zones_for(prog_name, i):
                guard.claim('toggle', y_names[z], prog_name, i)
                p.toggle(zt[z], cmds['single'])
            for z in double_zones_for(prog_name, i):
                guard.claim('toggle', y_names[z], prog_name, i)
                p.toggle(zt[z], cmds['double'])
            for z in long_off_zones_for(prog_name, i):
                guard.claim('long_off', y_names[z], prog_name, i)
                p.force_off(zt[z], cmds['long'])
            # triple: cmds['triple'] to wolny bit M (impuls PLS), celowo
            # niepodpiety — przeznaczenie nieustalone (patrz docstring modulu).
            # Wszystkie 4 komendy sa jednak wystawiane do diagnostyki (nizej),
            # niezaleznie od tego czy sterują strefą — panel pokazuje kazde
            # wcisniecie, tez potrojne.

    groups_done = []
    for i, cmds in all_cmds:
        grp = group_single_for(prog_name, i) if group_single_for else None
        if vspace is not None and vspace.get('table'):
            grp = None
        if grp:  # wszystkie strefy grupy := NOT ref (stan ref sprzed zmiany, przez bity pomocnicze)
            g_on, g_off = 'g_on%02d' % i, 'g_off%02d' % i
            k = len(groups_done)
            assert k < 8, 'bity grup M496..M511 wyczerpane'
            p.dev(g_on, 'M%d' % (496 + 2 * k), 'GRUPA %02d wlacz' % i)
            p.dev(g_off, 'M%d' % (497 + 2 * k), 'GRUPA %02d wylacz' % i)
            groups_done.append(i)
            ref = zt[grp['ref']]
            p.LD(cmds['single']).AND(ref).OUT(g_off)
            p.LD(cmds['single']).ANI(ref).OUT(g_on)
            for z in grp['zones']:
                p.LD(g_off).RST(zt[z])
                p.LD(g_on).SET(zt[z])

    if vspace is not None:
        # Kazde klikniecie przelacza tez lampke wirtualna (stacja, typ, przycisk)
        me = vspace['station']
        vr = vspace.get('d_vreq')
        if vr is not None:
            # Skrzynka lampek wirtualnych: wezel (HA) wpisuje D88..D95 (uklad jak D24..D31: 2 slowa na typ,
            # bit b = przycisk b), PLC rozpakowuje do M400..M495 (24 bity na typ), przelacza lampke jak klikniecie, zeruje slowa.
            m0 = vspace['m_vreq']
            with p.module('vreq', M=(m0, m0 + 95)):
                p.dev('m8000', 'M8000', 'RUN monitor (system)')
                p.dev('m8002', 'M8002', 'Initial pulse (system)')
                for t in range(1, 5):
                    for half in range(2):
                        p.dev('vq_%d_%d' % (t, half), 'D%d' % (vr + 2 * (t - 1) + half),
                              'LAMPKA WIRT zadanie typ%d %s' % (t, 'lo' if half == 0 else 'hi'))
                    for b in range(24):
                        p.dev('vrq_%d_%02d' % (t, b), 'M%d' % (m0 + 24 * (t - 1) + b), 'ZDALNIE przelacz t%d b%02d' % (t, b))
                for t in range(1, 5):
                    p.LD('m8002').MOV('K0', 'vq_%d_0' % t)
                    p.LD('m8002').MOV('K0', 'vq_%d_1' % t)
                    p.LD('m8000').MOV('vq_%d_0' % t, 'K4M%d' % (m0 + 24 * (t - 1)))
                    p.LD('m8000').MOV('vq_%d_1' % t, 'K2M%d' % (m0 + 24 * (t - 1) + 16))
        for i, cmds in all_cmds:
            for t, key in enumerate(CLICK_TYPES, 1):
                v = 'v%d_%d_%02d' % (me, t, i)
                p.dev(v, 'M%d' % vspace_m(vspace, me, t, i), 'VIRT st%d %s btn%02d' % (me, key, i))
                if vr is None:
                    p.toggle(v, cmds[key])
                else:  # toggle on a click OR a remote request (one coil, XOR-latch like toggle())
                    rq = 'vrq_%d_%02d' % (t, i)
                    p.LD(cmds[key]).OR(rq).ANI(v).LD(v).ANI(cmds[key]).ANI(rq).ORB().OUT(v)
        if vr is not None:
            for t in range(1, 5):
                p.LD('m8000').MOV('K0', 'vq_%d_0' % t)
                p.LD('m8000').MOV('K0', 'vq_%d_1' % t)
        if vspace.get('table'):
            _add_table(p, vspace, n_buttons, zt)
            _add_vspace_sync(p, vspace, n_buttons, zt, y_names)   # OUT Y po zadaniach HA, obraz Y po OUT Y
        else:
            for z in range(n_buttons):
                p.LD(zt[z]).OUT(y_names[z])
            _add_vspace_sync(p, vspace, n_buttons, zt)   # obraz Y po OUT Y

    # Diagnostyka read-only: latch ostatniej komendy do rejestrow D dla panelu
    # (bity KOMENDA to impulsy PLS = 1 skan, nie do wypollowania). Patrz
    # _add_command_diag i stations/config.py (KONTRAKT).
    if enable_cmd_diag:
        _add_command_diag(p, all_cmds, cmd_seq_reg, cmd_last_reg)

    if auto_off_hours_for is not None:
        with p.module('autooff', C=(0, n_buttons - 1)):
            for i in range(n_buttons):
                hours = auto_off_hours_for(prog_name, i)
                if hours is not None:
                    p.auto_off(zt[i], hours * 60)

    p.END()
    _short_comments(p)
    return p, y_names
