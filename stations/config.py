#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Konfiguracja stacji Fazy 1 — lista PLC, timing klasyfikatora, mapowanie
komend (SINGLE/DOUBLE/LONG) na strefy. Bez sieci.

Nazwa programu FX <= 8 znakow (ograniczenie GX Works2). Kazda stacja ma
identyczny uklad I/O w tej fazie (24 przyciski / 24 strefy) — realne etykiety
stref i przypisania sa placeholderami do podmiany, gdy bedzie znana mapa
obiektu (mieszkania/strefy per stacja).
"""

N_BUTTONS = 24

# Progi klasyfikatora kliknac — WSPOLNE dla wszystkich przyciskow na kazdej
# stacji. Zmiana tutaj = zmiana dla wszystkich 24 wejsc naraz (wymog usera).
# Skalibrowane na testach z fizycznym przyciskiem (2026-07-11): D2 poprawnie
# liczy 2/3 klikniecia w oknie K4. LONG_PRESS ustawiony na 2s wg wymagania
# uzytkownika (LONG ma wylaczac liste stref po 2s przytrzymania).
WINDOW = 'K4'         # 400 ms okna wielokrotnego kliknicia (timer 100 ms)
LONG_PRESS = 'K20'    # 2000 ms (2 s) progu dlugiego przytrzymania

# --- Mapowanie komend -> strefy -------------------------------------------
# Kazdy przycisk generuje 4 komendy (SINGLE/DOUBLE/TRIPLE/LONG). Domyslnie
# tylko SINGLE steruje (wlasna strefa, toggle). DOUBLE i LONG maja INNE
# zestawy stref niz SINGLE (nadpisania per stacja+przycisk) — TRIPLE
# zostaje na razie calkowicie wolnym bitem (decyzja uzytkownika 2026-07-11,
# jeszcze nieustalone przeznaczenie).
#
# Semantyka:
#   SINGLE -> toggle (przelacza stan) skonfigurowanych stref.
#   DOUBLE -> toggle skonfigurowanych stref (INNYCH niz SINGLE — np. strefa
#             wspolna/sasiednia, nie tylko wlasna).
#   LONG   -> force_off (bezwarunkowe wylaczenie, NIE toggle) skonfigurowanej
#             LISTY stref — bo stacja obsluguje rozne mieszkania, LONG ma
#             gasic konkretny, wybrany zestaw (nie wszystkie 24 na raz).
#
# Kazda strefa moze miec TYLKO JEDNEGO wlasciciela W OBREBIE JEDNEGO TYPU
# komendy (np. dwa przyciski nie moga obie miec tej samej strefy w SINGLE —
# to bylby przypadkowy double-coil / literowka w konfiguracji). Miedzy
# roznymi typami komend (SINGLE vs DOUBLE vs LONG) dzielenie tej samej
# strefy jest OK i oczekiwane (np. przycisk A steruje strefa 5 przez SINGLE,
# a przycisk B moze ja zbiorczo wylaczac przez LONG).
#
# Przyklady (na razie puste — czekamy na realna mape mieszkan/stref):
#   SINGLE_ZONE_OVERRIDES = {'PLC1': {0: [0, 1, 2]}}       # przycisk 00 -> strefy 0,1,2
#   DOUBLE_ZONE_OVERRIDES = {'PLC1': {0: [10, 11]}}        # przycisk 00 DOUBLE -> strefy 10,11
#   LONG_OFF_ZONE_OVERRIDES = {'PLC1': {0: [0, 1, 2, 3]}}  # przycisk 00 LONG -> gasi strefy 0-3 (np. jedno mieszkanie)
# Od 2026-12-03 (wariant C) dla stacji z TABLE_STATIONS przypisania SINGLE/DOUBLE/GROUP_SINGLE ponizej NIE sa
# kompilowane w program: sa tylko zrodlem wierszy domyslnych (`tools/links_tool.py defaults`). Edycja dzialajacych
# powiazan: panel HA „Powiazania” -> „Przyciski (PLC)”. Zmiana tutaj nie zmienia PLC bez migracji store HA.
# Wlasciciel 2026-12-02: PLC1 X5/X6 i Y5/Y6 (X5 lezy przy Y6). SINGLE obu przyciskow = grupa
# (GROUP_SINGLE), DOUBLE: X5 przelacza tylko Y6, X6 tylko Y5.
SINGLE_ZONE_OVERRIDES = {'PLC1': {5: [], 6: [], 17: [], 18: []}}
DOUBLE_ZONE_OVERRIDES = {'PLC1': {5: [6], 6: [5], 17: [17], 18: [18]}}
# SINGLE jako grupa: wszystkie strefy grupy dostaja stan PRZECIWNY do strefy odniesienia ('ref').
# Rowne stany = zwykly toggle calej grupy; rozne stany = ref ON -> obie OFF, ref OFF -> obie ON.
# X5 -> ref Y6, X6 -> ref Y5 — potwierdzone przez wlasciciela na przyciskach 2026-12-02.
GROUP_SINGLE = {'PLC1': {5: {'zones': [5, 6], 'ref': 6}, 6: {'zones': [5, 6], 'ref': 5},
                         # owner 2026-12-03: X21/X22 (Y21/Y22) like X5/X6, then buttons swapped
                         17: {'zones': [17, 18], 'ref': 17}, 18: {'zones': [17, 18], 'ref': 18}}}
LONG_OFF_ZONE_OVERRIDES = {}

# --- Auto-off po czasie (opcjonalne, per strefa) --------------------------
# Wymusza wylaczenie strefy po N GODZINACH CIAGLEGO wlaczenia, niezaleznie
# co ja wlaczylo (przycisk, PC przez webapp). Domyslnie WYLACZONE dla
# wszystkich stref (pusta konfiguracja = brak auto-off). Zeby wlaczyc dla
# konkretnej strefy: {'PLC1': {5: 6}} = strefa 05 na PLC1 gasnie po 6h.
# Dziala niezaleznie od PC (logika w drabince, patrz auto_off() w fx3u.dsl)
# — przetrwa restart/brak polaczenia z panelem web.
#
# Przyklad:
#   AUTO_OFF_HOURS = {'PLC1': {5: 6}, 'PLC2': {0: 12}}
AUTO_OFF_HOURS = {}

# --- Diagnostyka komend (read-only, dla panelu web) -----------------------
# Bity KOMENDA klasyfikatora (single/double/triple/long) to impulsy PLS —
# aktywne DOKLADNIE 1 skan PLC (kilka ms), wiec NIE do zlapania pollingiem po
# porcie 9600 (round-trip = dziesiatki-setki ms). Zeby panel web mogl pokazac
# kazde wcisniecie (pojedyncze/podwojne/potrojne/dlugie), program PLC latchuje
# OSTATNIA wykryta komende do dwoch rejestrow D (patrz build_station.py:
# _add_command_diag). Panel je odpytuje — ZERO zapisu do PLC (zgodne z zasada
# "najpierw odczyt"). To jest KONTRAKT wspoldzielony miedzy programem PLC
# (build_station) a panelem (webapp/app.py) — jedno zrodlo prawdy tutaj.
ENABLE_CMD_DIAG = True   # False = nie generuj modulu diagnostyki w programie PLC
CMD_SEQ_REG = 'D100'     # licznik komend: +1 na kazda wykryta komende (dowolny przycisk)
CMD_LAST_REG = 'D101'    # ostatnia komenda spakowana: przycisk*10 + typ
CMD_TYPE_CODES = {1: 'SINGLE', 2: 'DOUBLE', 3: 'TRIPLE', 4: 'LONG'}  # kod typu -> nazwa

# Computer Link init w programie PLC (MOV do D8120/D8121). WYLACZONE 2026-07-12
# po audycie sprzetowym: wbudowany port CPU FX3U obsluguje TYLKO Programming
# Communication, nie Computer Link (ten wymaga FX3U-485-BD/ADP) — inicjalizacja
# D8120 na wbudowanym porcie byla bledna. Sterowanie z PC idzie teraz przez
# Programming Communication (webapp/plc_pilot, fxplc), bez zmiany D8120 w
# programie. Ustaw z powrotem na True TYLKO gdy dokupisz FX3U-485-BD i wrocisz
# do Computer Link (patrz dokumenty projektowe autora).
ENABLE_COMPUTER_LINK = False
# Wspolna wirtualna przestrzen M.
# Lampka (stacja s, typ t 1..4, przycisk b) = M(m_base + m_station*s + 32*(t-1) + b); obraz bloku
# stacji s: wlasny w D24..D31, cudze w D48+8*s; zadania ON D36..D37 / OFF D38..D39 (bit = strefa).
# Strefa z: bit stanu M(m_zone+z) (toggle/SET/RST), Y = LD M OUT Y.
VSPACE_STATIONS = {'PLC1', 'PLC2'}   # PLC1: wezel plc1 2026-12-02; PLC3 bez zmian
VSPACE = {'n_stations': 4, 'm_base': 512, 'm_station': 128,
          # okno statusu D24..D40 (jeden odczyt ESP): D24..D31 obraz wlasnego bloku, D32..D33 obraz Y,
          # D34 epoka, D35 sygnatura, D36..D39 zadania ON/OFF, D40 licznik przyjetych zadan
          'd_status': 24, 'd_own': 24, 'd_copy': 48,   # cudze bloki: D48 + 8*stacja
          'd_epoch_latch': 'D200',                     # latch D100-D399 (naglowek PLC2 2026-12-02)
          'signature': 22099,                          # stala 'VS'; 0 = STOP albo inny program
          # D41 = mozliwosci programu (bit0 = skrzynka zegara); D80..D86 czas dla TWR, D87 = zadanie 1
          'd_clock': 80,  # D41 bit0 liczy generator
          # D88..D95 zadania przelaczenia lampek wirtualnych z HA (D41 bit1), rozpakowane do M400..M495
          'd_vreq': 88, 'm_vreq': 400,
          'm_req': (300, 363), 'm_zone': 364}

# Wariant C: tabela powiazan wlasnej stacji w D.
# Wspolny latch obu PLC D202..D399: D202 magic, D203 wersja, D204 = NOT wersja, D206 + 2*r wiersz
# (r = 24*(typ-1) + przycisk; slowo lo = strefy 0..15, hi = strefy 16..23 | akcja << 8 | ref << 10),
# Commit D592..D594 (suma, wersja, epoka; jedna ramka 3 slowa, poza latch): PLC kopiuje staging tylko przy
# epoce = D200 (STOP->RUN miedzy zapisem stagingu a commitem). PLC liczy tez sume
# kroczaca D206..D397 (Z0, jedno slowo na skan) i przy niezgodnosci z D205 przechodzi na 1:1. Strefa przejsciowa D400..D591 (ten sam uklad). Wlaczenie w programie:
# klucz 'table' w VSPACE stacji; bez niego stale przypisania jak dzis.
TABLE = {'d_head': 202, 'd_rows': 206, 'n_rows': 96, 'd_stage': 400,
         'd_commit': 592,                                  # D592 suma, D593 wersja, D594 epoka
         'd_work': 600,                                    # D600..D607 robocze, D608..D615 v_prev, D616..D621
         'm_pend': 1024, 'm_flags': 1152, 'm_act': 1168,   # pend 4x32 bity, flagi, rozpakowane slowo hi
         'magic': 18008,                                   # 0x4658 'FX'
         'actions': {'toggle': 0, 'on': 1, 'off': 2, 'group': 3}}


TABLE_STATIONS = {'PLC1', 'PLC2'}

# Nazwy i pomieszczenia (wlasciciel 2026-12-03, PLC1 = Mieszkanie 1 / M1). Indeks = numer strefy/przycisku (Y/X = zapis
# osemkowy indeksu: 8 -> Y10/X10). Jedno zrodlo dla webapp/zones_config.json, dashboardu HA i nazw encji.
# '(?)' = hipoteza do potwierdzenia przez wlasciciela. Bez wpisu: 'Strefa NN' / 'Przycisk NN', pomieszczenie 'Inne'.
# Wlasciciel 2026-12-04: parter Mieszkania 1 = PLC2 (test na zywo: X1, X10 na PLC2; historia HA 3.12: Y2-Y9 na
# PLC2). 3.12 nazwy trafily omylkowo do PLC1 — wycofane (PLC1 bez nazw, poza X23 -> WLED, potwierdzonym w HA).
AREAS = {'PLC2': ['Wejście i korytarz', 'Kuchnia i jadalnia', 'Salon', 'Łazienka i garderoba', 'Taras'],
         'PLC1': ['Łazienka i garderoba']}
ZONE_INFO = {'PLC2': {
    0: ('Nic nie podłączone', 'Wejście i korytarz'),
    1: ('Lampki przy wejściu', 'Wejście i korytarz'),
    2: ('Łazienka – lampa', 'Łazienka i garderoba'),
    3: ('Garderoba', 'Łazienka i garderoba'),
    4: ('Nad stołem', 'Kuchnia i jadalnia'),
    5: ('Półwysep 1', 'Kuchnia i jadalnia'),
    6: ('Półwysep 2', 'Kuchnia i jadalnia'),
    8: ('Taras (?) – nic nie świeci', 'Taras'),
    9: ('Gniazdko – drzewo w rogu', 'Salon'),
}}
BUTTON_INFO = {'PLC2': {
    0: ('Wejście, dalej od drzwi', 'Wejście i korytarz'),
    1: ('Wejście, przy drzwiach (długie = parter off)', 'Wejście i korytarz'),
    2: ('Łazienka', 'Łazienka i garderoba'),
    3: ('Garderoba', 'Łazienka i garderoba'),
    4: ('Ściana przy półwyspie', 'Kuchnia i jadalnia'),
    5: ('Koniec korytarza, dalszy', 'Kuchnia i jadalnia'),
    6: ('Koniec korytarza, bliższy', 'Kuchnia i jadalnia'),
    8: ('Wyjście na taras (kuchnia i jadalnia)', 'Taras'),
    9: ('Ściana przy telewizorze', 'Salon'),
}, 'PLC1': {
    19: ('X23 – WLED łazienka', 'Łazienka i garderoba'),
}}


def zone_info(prog_name, i):
    return ZONE_INFO.get(prog_name, {}).get(i, ('Strefa %02d' % i, 'Inne'))


def button_info(prog_name, i):
    return BUTTON_INFO.get(prog_name, {}).get(i, ('Przycisk %02d' % i, 'Inne'))


def vspace_for(prog_name, station_index):
    """Konfiguracja przestrzeni dla stacji albo None (stacja bez synchronizacji)."""
    if prog_name not in VSPACE_STATIONS:
        return None
    return dict(VSPACE, station=station_index, table=TABLE if prog_name in TABLE_STATIONS else None)

STATIONS = [
    {'prog_name': 'PLC1', 'label': 'Stacja 1', 'station_number': 0},
    {'prog_name': 'PLC2', 'label': 'Mieszkanie 1', 'station_number': 1},  # wlasciciel 2026-12-04: M1 = PLC2
    {'prog_name': 'PLC3', 'label': 'Stacja 3', 'station_number': 2},
]


def single_zones_for(prog_name, button_index):
    """Lista indeksow stref, ktore SINGLE przycisku button_index ma przelaczac
    (toggle) na stacji prog_name. Domyslnie: tylko wlasna strefa."""
    return SINGLE_ZONE_OVERRIDES.get(prog_name, {}).get(button_index, [button_index])


def group_single_for(prog_name, button_index):
    """Grupa SINGLE przycisku: {'zones': [...], 'ref': strefa} albo None."""
    return GROUP_SINGLE.get(prog_name, {}).get(button_index)


def double_zones_for(prog_name, button_index):
    """Lista indeksow stref, ktore DOUBLE przycisku ma przelaczac (toggle).
    Domyslnie: brak (pusta lista) — nie ustalono jeszcze przypisan."""
    return DOUBLE_ZONE_OVERRIDES.get(prog_name, {}).get(button_index, [])


def long_off_zones_for(prog_name, button_index):
    """Lista indeksow stref, ktore LONG (2s) ma bezwarunkowo wylaczac
    (force_off, nie toggle). Domyslnie: brak (pusta lista)."""
    return LONG_OFF_ZONE_OVERRIDES.get(prog_name, {}).get(button_index, [])


def auto_off_hours_for(prog_name, zone_index):
    """Liczba godzin ciaglego wlaczenia, po ktorej strefa zone_index gasnie
    automatycznie na stacji prog_name. None = auto-off wylaczony (domyslnie)."""
    return AUTO_OFF_HOURS.get(prog_name, {}).get(zone_index)
