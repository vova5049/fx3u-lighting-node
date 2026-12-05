#!/usr/bin/env python3
"""Rysunki SVG do instrukcji (docs/instrukcja/img/*.svg). Uruchom po zmianie architektury:

    python3 tools/draw_instrukcja_diagramy.py             # PL -> docs/instrukcja/img
    python3 tools/draw_instrukcja_diagramy.py --lang en   # EN -> docs/manual/img

SVG działa w PDF (Chrome) i na GitHubie. Kolory: niebieski = sieć/MQTT, pomarańczowy = urządzenie,
fioletowy = dane/logika, zielony = PLC, szary = człowiek/PC. Brak zewnętrznych zależności.
"""
from __future__ import annotations

import sys
from pathlib import Path
from xml.sax.saxutils import escape

OUT = Path(__file__).resolve().parents[1] / 'docs/instrukcja/img'
C = dict(net='#1f63c6', dev='#c56a00', data='#7b3fa6', plc='#1d7f4e', pc='#555555', bad='#b3261e')
FILL = dict(net='#e8f0fb', dev='#fbf0e3', data='#f2eaf8', plc='#e6f4ec', pc='#f0f0f0', bad='#fbe9e7')

# Wersja angielska (--lang en): napis PL -> EN. Rysunek jest jeden; zmienia się tylko tekst.
# W trybie EN napis spoza EN_TXT i spoza NEUTRAL przerywa budowę (żaden polski napis nie zostaje).
EN_TXT = {
    'Telefon, przeglądarka': 'Phone, web browser', 'w domu albo przez VPN': 'at home or through VPN',
    'Komputer serwisowy': 'Service PC', 'wydania, OTA, most': 'releases, OTA, bridge',
    'Raspberry Pi (serwer domowy)': 'Raspberry Pi (home server)',
    'panel „Powiązania”': 'panel "Powiązania"', 'pulpit „Oświetlenie”': 'dashboard "Oświetlenie"',
    'Broker MQTT': 'MQTT broker', 'konta i ACL': 'accounts and ACL', 'lokalnie': 'local',
    'taśma LED': 'LED strip', 'Szafa sterownika PLC1': 'PLC1 cabinet', 'Szafa sterownika PLC2': 'PLC2 cabinet',
    'program drabinkowy': 'ladder program', 'tabela powiązań': 'link table', 'Węzeł ESP32-C6': 'ESP32-C6 node',
    'XIAO wewnątrz PLC': 'XIAO in the PLC', 'port programujący': 'programming port', 'przyciski X': 'buttons X',
    'lampy Y': 'lamps Y', 'ESP-NOW: radio węzeł–węzeł, bez brokera i bez HA':
    'ESP-NOW: radio node to node, without broker and without HA',
    'Złącze MINI-DIN': 'MINI-DIN port', 'kabel SC-09, GX': 'SC-09 cable, GX', '(obcy nadawca)': '(other sender)',
    'Układ RS-422 (IC1)': 'Transceiver IC1', 'RX ← zapytania': 'RX ← requests', 'TX → odpowiedzi': 'TX → responses',
    'para RS-422': 'RS-422 pair', 'przecięcie ścieżki': 'track cut', 'Węzeł XIAO ESP32-C6':
    'XIAO ESP32-C6 node', 'nasłuch': 'listen', 'nadawanie': 'transmit', 'odbiór': 'receive',
    'zapytania z MINI-DIN': 'requests from MINI-DIN',
    '5 przewodów do płytki FX3U-IF: D1, D2, D3, GND, +3,3 V. Bez rezystorów i bramek.':
    '5 wires to the FX3U-IF board: D1, D2, D3, GND, +3.3 V. No resistors and no gates.',
    'Przycisk X': 'Button X', 'wejście 24 V': '24 V input', 'Bit pośredni M': 'Intermediate bit M',
    'Klasyfikator': 'Classifier', '1x, 2x, 3x, długie': '1x, 2x, 3x, long',
    'okno 400 ms, długie 2 s': '400 ms; long = 2 s', 'Lampka wirtualna': 'Virtual lamp',
    'bit M512+ zmienia stan': 'M512+ changes state', 'po każdym kliknięciu': 'after each click',
    'Wiersz tabeli': 'Table row', 'strefy + akcja': 'zones + action', 'Bity stanu stref': 'Zone state bits',
    'przełącz / włącz / wyłącz': 'toggle / on / off', 'Wyjście Y': 'Output Y', 'przekaźnik, lampa': 'relay, lamp',
    'akcja wiersza (jeden wiersz na skan)': 'row action, one row in a scan',
    'Żądania z zewnątrz': 'External requests', 'HA, inny PLC (ESP-NOW)': 'HA, other PLC (ESP-NOW)',
    'OFF wygrywa w tym samym skanie': 'OFF wins in the same scan',
    'Tabela pusta albo uszkodzona (D621 ≠ 3)': 'Table empty or damaged (D621 ≠ 3)',
    'kliknięcie 1x przełącza „swoją” strefę 1:1 — światło działa zawsze':
    'a 1x click toggles "its" zone 1:1 — the light always works',
    'Panel HA': 'HA panel', '„Powiązania”': '"Powiązania"', 'edycja wierszy': 'row edit',
    'Podpis ECDSA': 'ECDSA signature', 'blob FXL1 dla stacji': 'FXL1 blob for the station',
    'wersja rośnie': 'version increases', 'Węzeł stacji': 'Station node', 'sprawdza podpis,': 'checks signature,',
    'stację i wersję': 'station and version', 'Zapis bez STOP': 'Write without STOP',
    'strefa D400..D591': 'area D400..D591', 'po 32 słowa': '32 words at a time', 'Odczyt kontrolny': 'Check read',
    'porównanie słowo': 'compare word', 'po słowie': 'by word', 'Zatwierdzenie': 'Commit',
    'suma, wersja, epoka': 'sum, version, epoch', 'PLC w jednym skanie': 'PLC in one scan',
    'kopiuje do D206..D397': 'copies to D206..D397', 'Stan między PLC (ESP-NOW)': 'State between PLCs (ESP-NOW)',
    'Każdy węzeł co 100 ms czyta okno D24..D41 (lampki wirtualne, Y, epoka, sygnatura).':
    'Every 100 ms, each node reads the window D24..D41 (virtual lamps, Y, epoch, signature).',
    'Ramka STATE (72 B, HMAC-SHA256): od razu po zmianie, bez zmiany co 2 s.':
    'STATE frame (72 B, HMAC-SHA256): immediately after a change, every 2 s without a change.',
    'Inne węzły wpisują kopię do D48 + 8·s oraz wykonują wiersze „między stacjami”:':
    'Other nodes write a copy to D48 + 8·s and execute the rows "between stations":',
    'D621 = 1, potem 3': 'D621 = 1, then 3',
    'kliknięcie w PLC1 → żądanie ON/OFF w D36..D39 w PLC2. Zmiana starsza niż 3 s = nowa baza, bez akcji.':
    'click in PLC1 → ON/OFF request in D36..D39 in PLC2. A change older than 3 s = new base, no action.',
    '1. PC: różnice': '1. PC: differences', 'źródło .gxw albo CSV': 'source .gxw or CSV',
    'token do zatwierdzenia': 'token for approval', '2. PC: podpis': '2. PC: signature',
    'publikacja retained': 'publish retained', '3. Węzeł: kontrola': '3. Node: check',
    'podpis, stacja, seq,': 'signature, station, seq,', 'baza = obraz w PLC': 'base = image in PLC',
    '4. HA: Instaluj': '4. HA: install', 'encja „Program PLC”': '"Instaluj" in entity',
    'decyzja człowieka': '"Program PLC", a person', '5. Węzeł: kopia': '5. Node: copy', 'baza i nowy obraz': 'base and new image',
    'we flash + znacznik': 'in flash + marker', 'sprawdzony odczytem': 'checked by a read',
    '7. Zapis bloków': '7. Block write', 'tylko zmienione bloki': 'only changed blocks',
    'odczyt każdego bloku': 'read of each block', '8. Pełny odczyt': '8. Full read-back',
    'obraz = nowy obraz': 'image = new image', 'bajt w bajt': 'byte by byte', 'znacznik skasowany': 'marker erased',
    'raport w HA': 'report in HA',
    'Reset węzła w trakcie (kroki 6–8): PLC czeka na „Napraw PLC (recover)” — węzeł ma obie kopie.':
    'Node reset in steps 6–8: the PLC waits for "Napraw PLC (recover)" (repair) — the node has both copies.',
}
NEUTRAL = {'Home Assistant', 'TLS, port 8883', 'HTTP', 'MQTT TLS', 'WLED', 'MQTT', 'FX3U-48M', 'UART', 'Wi-Fi, MQTT TLS',
           'MAX3488 / HVD32', 'R (pin 2) →', '← D (pin 3)', 'CPU FX3U', 'PLC', 'D2 (GPIO2)', 'D3 (GPIO21)',
           'D1 (GPIO1)', 'D3 → RX CPU', 'in_remap: X → M', 'D206..D397', 'M364..M387', 'LD M → OUT Y',
           'D36..D39: ON / OFF', 'links/table', '(retained)', 'D592..D594', 'ECDSA P-256',
           '6. PLC: STOP', '9. RUN'}
EN = False


class Svg:
    def __init__(self, w: int, h: int):
        self.w, self.h, self.items = w, h, []

    def box(self, x, y, w, h, lines, kind='pc', title=None, rx=8, dash=False, size=15):
        d = ' stroke-dasharray="6 4"' if dash else ''
        self.items.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{FILL[kind]}" '
                          f'stroke="{C[kind]}" stroke-width="2"{d}/>')
        ty = y + 20
        if title:
            self.text(x + 10, y + 20, title, kind, bold=True, size=size + 1, anchor='start')
            ty = y + 40
        lines = [lines] if isinstance(lines, str) else lines
        if lines and not title:  # centred block of lines
            ty = y + h / 2 - (len(lines) - 1) * (size + 4) / 2 + size / 3
            for i, s in enumerate(lines):
                self.text(x + w / 2, ty + i * (size + 4), s, kind if i == 0 else 'pc', bold=i == 0, size=size)
        else:
            for i, s in enumerate(lines):
                self.text(x + 10, ty + i * (size + 4), s, 'pc', size=size, anchor='start')

    def text(self, x, y, s, kind='pc', bold=False, size=13, anchor='middle', en=None):
        b = ' font-weight="bold"' if bold else ''
        if EN and en is not None:   # napis zależny od miejsca (ten sam tekst PL, inny EN)
            s = en
        elif EN and s:
            if s not in EN_TXT and s not in NEUTRAL:
                raise SystemExit(f'brak tłumaczenia EN: {s!r}')
            s = EN_TXT.get(s, s)
        self.items.append(f'<text x="{x:.0f}" y="{y:.0f}" font-size="{size}" text-anchor="{anchor}" '
                          f'fill="{C[kind] if kind != "pc" else "#222"}"{b}>{escape(s)}</text>')

    def arrow(self, pts, kind='net', label=None, lx=None, ly=None, dash=False, both=False, anchor='middle'):  # noqa
        p = ' '.join(f'{x},{y}' for x, y in pts)
        d = ' stroke-dasharray="7 5"' if dash else ''
        st = f' marker-start="url(#a_{kind})"' if both else ''
        self.items.append(f'<polyline points="{p}" fill="none" stroke="{C[kind]}" stroke-width="2.2"{d}'
                          f' marker-end="url(#a_{kind})"{st}/>')
        if label:
            if lx is None:
                (x1, y1), (x2, y2) = pts[0], pts[-1]
                lx, ly = (x1 + x2) / 2, (y1 + y2) / 2 - 7
            for i, s in enumerate(label.split('\n')):
                self.text(lx, ly + i * 16, s, kind, size=14, anchor=anchor)

    def cut(self, x, y, r=8):
        self.items.append(f'<path d="M{x-r},{y-r} L{x+r},{y+r} M{x-r},{y+r} L{x+r},{y-r}" stroke="{C["bad"]}" '
                          f'stroke-width="3"/>')

    def save(self, name):
        marks = ''.join(
            f'<marker id="a_{k}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" '
            f'orient="auto-start-reverse"><path d="M0,0 L10,5 L0,10 z" fill="{v}"/></marker>' for k, v in C.items())
        svg = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.w} {self.h}" width="{self.w}" '
               f'height="{self.h}" font-family="DejaVu Sans, Arial, sans-serif"><defs>{marks}</defs>'
               f'<rect width="100%" height="100%" fill="#ffffff"/>' + ''.join(self.items) + '</svg>\n')
        (OUT / name).write_text(svg, encoding='utf-8')


def architektura():
    s = Svg(1000, 630)
    # top: people and PC
    s.box(30, 20, 210, 60, ['Telefon, przeglądarka', 'w domu albo przez VPN'], 'pc')
    s.box(760, 20, 210, 60, ['Komputer serwisowy', 'wydania, OTA, most'], 'pc')
    # broker-host
    s.box(200, 120, 600, 160, [], 'net', title='Raspberry Pi (serwer domowy)')
    s.box(225, 165, 250, 95, ['Home Assistant', 'panel „Powiązania”', 'pulpit „Oświetlenie”'], 'data')
    s.box(525, 165, 250, 95, ['Broker MQTT', 'TLS, port 8883', 'konta i ACL'], 'net')
    s.arrow([(475, 212), (525, 212)], 'net', both=True)
    s.text(500, 196, 'lokalnie', 'net', size=12)
    s.arrow([(135, 80), (135, 210), (225, 210)], 'pc', 'HTTP', 160, 150, both=True)
    s.arrow([(865, 80), (865, 212), (775, 212)], 'net', 'MQTT TLS', 905, 150, both=True)
    # WLED
    s.box(840, 300, 140, 60, ['WLED', 'taśma LED'], 'dev')
    s.arrow([(840, 330), (700, 330), (700, 282)], 'net', 'MQTT', 760, 322, both=True)
    # PLC cabinets
    for i, x in enumerate((40, 520)):
        n = i + 1
        s.box(x, 400, 440, 190, [], 'plc', title=f'Szafa sterownika PLC{n}')
        s.box(x + 15, 440, 180, 90, ['FX3U-48M', 'program drabinkowy', 'tabela powiązań'], 'plc')
        s.box(x + 245, 440, 180, 90, ['Węzeł ESP32-C6', 'XIAO wewnątrz PLC', 'port programujący'], 'dev')
        s.arrow([(x + 195, 485), (x + 245, 485)], 'dev', both=True)
        s.text(x + 220, 474, 'UART', 'dev', size=13)
        s.box(x + 15, 545, 100, 34, ['przyciski X'], 'pc', size=13)
        s.box(x + 125, 545, 80, 34, ['lampy Y'], 'pc', size=13)
    s.arrow([(375, 440), (375, 340), (560, 340), (560, 282)], 'net', 'Wi-Fi, MQTT TLS', 466, 332)
    s.arrow([(855, 440), (855, 380), (620, 380), (620, 282)], 'net')
    s.arrow([(335, 530), (335, 615), (815, 615), (815, 530)], 'net', dash=True, both=True)
    s.text(575, 607, 'ESP-NOW: radio węzeł–węzeł, bez brokera i bez HA', 'net', size=14)
    s.save('architektura.svg')


def tor_sygnalu():
    s = Svg(1000, 490)
    s.box(20, 60, 170, 110, ['Złącze MINI-DIN', 'kabel SC-09, GX', '(obcy nadawca)'], 'pc')
    s.box(290, 40, 220, 170, [], 'dev', title='Układ RS-422 (IC1)')
    s.text(400, 95, 'MAX3488 / HVD32', 'pc', size=14)
    s.text(300, 140, 'R (pin 2) →', 'pc', size=14, anchor='start')
    s.text(300, 185, '← D (pin 3)', 'pc', size=14, anchor='start')
    s.box(760, 40, 220, 170, ['CPU FX3U', '', 'RX ← zapytania', 'TX → odpowiedzi'], 'plc')
    s.arrow([(190, 100), (290, 100)], 'pc', 'para RS-422', 240, 92, both=True)
    # R line: originally to CPU RX, now cut. D2 taps it before the cut, D3 drives the CPU side after the cut.
    s.items.append(f'<line x1="510" y1="135" x2="605" y2="135" stroke="{C["dev"]}" stroke-width="2.2"/>')
    s.cut(620, 135, 7)
    s.text(620, 115, 'przecięcie ścieżki', 'bad', size=14)
    s.arrow([(635, 135), (760, 135)], 'dev')
    for x in (605, 635):
        s.items.append(f'<circle cx="{x}" cy="135" r="4.5" fill="{C["dev"]}"/>')
    # TX line from CPU
    s.arrow([(760, 185), (510, 185)], 'plc')
    s.text(695, 204, 'odpowiedzi', 'plc', size=13, en='PLC')
    s.text(695, 219, 'PLC', 'plc', size=13, en='responses')
    s.items.append(f'<circle cx="745" cy="185" r="4.5" fill="{C["plc"]}"/>')
    # ESP
    s.box(330, 300, 470, 145, [], 'dev')
    s.text(565, 437, 'Węzeł XIAO ESP32-C6', 'dev', bold=True, size=15)
    s.box(345, 345, 130, 70, ['D2 (GPIO2)', 'nasłuch'], 'dev', size=14)
    s.box(500, 345, 130, 70, ['D3 (GPIO21)', 'nadawanie'], 'dev', size=14)
    s.box(655, 345, 130, 70, ['D1 (GPIO1)', 'odbiór'], 'dev', size=14)
    s.arrow([(605, 135), (605, 260), (410, 260), (410, 345)], 'dev', 'zapytania z MINI-DIN', 470, 252)
    s.arrow([(565, 345), (565, 290), (635, 290), (635, 135)], 'dev')
    s.text(705, 160, 'D3 → RX CPU', 'dev', size=13)
    s.arrow([(745, 185), (745, 345)], 'plc')
    s.text(500, 475, '5 przewodów do płytki FX3U-IF: D1, D2, D3, GND, +3,3 V. Bez rezystorów i bramek.', 'pc', size=14)
    s.save('tor-sygnalu.svg')


def logika():
    s = Svg(1000, 420)
    steps = [('Przycisk X', ['wejście 24 V']), ('Bit pośredni M', ['in_remap: X → M']),
             ('Klasyfikator', ['1x, 2x, 3x, długie', 'okno 400 ms, długie 2 s']),
             ('Lampka wirtualna', ['bit M512+ zmienia stan', 'po każdym kliknięciu']),
             ('Wiersz tabeli', ['D206..D397', 'strefy + akcja'])]
    x = 15
    for i, (t, ls) in enumerate(steps):
        s.box(x, 40, 180, 95, [t] + ls, 'data' if i >= 2 else 'pc', size=14)
        if i:
            s.arrow([(x - 18, 87), (x, 87)], 'data')
        x += 198
    s.box(560, 230, 210, 95, ['Bity stanu stref', 'M364..M387', 'przełącz / włącz / wyłącz'], 'plc', size=14)
    s.box(820, 230, 165, 95, ['Wyjście Y', 'LD M → OUT Y', 'przekaźnik, lampa'], 'plc', size=14)
    s.arrow([(895, 135), (895, 180), (665, 180), (665, 230)], 'data', 'akcja wiersza (jeden wiersz na skan)', 780, 172)
    s.arrow([(770, 277), (820, 277)], 'plc')
    s.box(40, 230, 230, 95, ['Żądania z zewnątrz', 'HA, inny PLC (ESP-NOW)', 'D36..D39: ON / OFF'], 'net', size=14)
    s.arrow([(270, 277), (560, 277)], 'net', 'OFF wygrywa w tym samym skanie', 415, 268)
    s.box(300, 345, 470, 60, ['Tabela pusta albo uszkodzona (D621 ≠ 3)',
                              'kliknięcie 1x przełącza „swoją” strefę 1:1 — światło działa zawsze'], 'bad', size=14)
    s.save('logika-plc.svg')


def tabela():
    s = Svg(1000, 450)
    s.box(20, 30, 200, 90, ['Panel HA', '„Powiązania”', 'edycja wierszy'], 'data')
    s.box(270, 30, 200, 90, ['Podpis ECDSA', 'blob FXL1 dla stacji', 'wersja rośnie'], 'data')
    s.box(520, 30, 200, 90, ['Broker MQTT', 'links/table', '(retained)'], 'net')
    s.box(770, 30, 210, 90, ['Węzeł stacji', 'sprawdza podpis,', 'stację i wersję'], 'dev')
    for a, b in ((220, 270), (470, 520), (720, 770)):
        s.arrow([(a, 75), (b, 75)], 'data')
    s.box(770, 170, 210, 95, ['Zapis bez STOP', 'strefa D400..D591', 'po 32 słowa'], 'dev')
    s.box(520, 170, 200, 95, ['Odczyt kontrolny', 'porównanie słowo', 'po słowie'], 'dev')
    s.box(270, 170, 200, 95, ['Zatwierdzenie', 'D592..D594', 'suma, wersja, epoka'], 'dev')
    s.box(20, 170, 200, 95, ['PLC w jednym skanie', 'kopiuje do D206..D397', 'D621 = 1, potem 3'], 'plc')
    s.arrow([(875, 120), (875, 170)], 'dev')
    s.arrow([(770, 217), (720, 217)], 'dev')
    s.arrow([(520, 217), (470, 217)], 'dev')
    s.arrow([(270, 217), (220, 217)], 'dev')
    s.box(20, 310, 960, 120, [], 'net', title='Stan między PLC (ESP-NOW)')
    s.text(30, 360, 'Każdy węzeł co 100 ms czyta okno D24..D41 (lampki wirtualne, Y, epoka, sygnatura).', 'pc',
           size=14, anchor='start')
    s.text(30, 380, 'Ramka STATE (72 B, HMAC-SHA256): od razu po zmianie, bez zmiany co 2 s.', 'pc', size=14, anchor='start')
    s.text(30, 400, 'Inne węzły wpisują kopię do D48 + 8·s oraz wykonują wiersze „między stacjami”:',
           'pc', size=14, anchor='start')
    s.text(30, 420, 'kliknięcie w PLC1 → żądanie ON/OFF w D36..D39 w PLC2. Zmiana starsza niż 3 s = nowa baza, bez akcji.',
           'pc', size=14, anchor='start')
    s.save('tabela-synchronizacja.svg')


def wydanie():
    s = Svg(1000, 330)
    steps = [('1. PC: różnice', ['źródło .gxw albo CSV', 'token do zatwierdzenia'], 'pc'),
             ('2. PC: podpis', ['ECDSA P-256', 'publikacja retained'], 'pc'),
             ('3. Węzeł: kontrola', ['podpis, stacja, seq,', 'baza = obraz w PLC'], 'dev'),
             ('4. HA: Instaluj', ['encja „Program PLC”', 'decyzja człowieka'], 'data'),
             ('5. Węzeł: kopia', ['baza i nowy obraz', 'we flash + znacznik'], 'dev')]
    x = 15
    for i, (t, ls, k) in enumerate(steps):
        s.box(x, 30, 180, 95, [t] + ls, k, size=14)
        if i:
            s.arrow([(x - 18, 77), (x, 77)], 'dev')
        x += 198
    steps2 = [('6. PLC: STOP', ['sprawdzony odczytem'], 'plc'),
              ('7. Zapis bloków', ['tylko zmienione bloki', 'odczyt każdego bloku'], 'plc'),
              ('8. Pełny odczyt', ['obraz = nowy obraz', 'bajt w bajt'], 'plc'),
              ('9. RUN', ['znacznik skasowany', 'raport w HA'], 'plc')]
    x = 800
    s.arrow([(890, 125), (890, 180)], 'dev')
    for i, (t, ls, k) in enumerate(steps2):
        s.box(x, 180, 180, 95, [t] + ls, k, size=14)
        if i < 3:
            s.arrow([(x, 227), (x - 18, 227)], 'plc')
        x -= 198
    s.text(500, 310, 'Reset węzła w trakcie (kroki 6–8): PLC czeka na „Napraw PLC (recover)” — węzeł ma obie kopie.',
           'bad', size=14)
    s.save('wydanie-programu.svg')


if __name__ == '__main__':
    if sys.argv[1:] == ['--lang', 'en']:
        EN, OUT = True, OUT.parents[1] / 'manual/img'
    elif sys.argv[1:]:
        sys.exit('użycie: draw_instrukcja_diagramy.py [--lang en]')
    OUT.mkdir(parents=True, exist_ok=True)
    for f in (architektura, tor_sygnalu, logika, tabela, wydanie):
        f()
    print('OK:', ', '.join(sorted(p.name for p in OUT.glob('*.svg'))))
