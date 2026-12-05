#!/usr/bin/env python3
"""Schemat podłączenia XIAO ESP32-C6 do portu programującego FX3U (A3, SVG + PDF).

    python3 tools/draw_schemat_xiao.py             # -> docs/schematy/eplan/fx3u-xiao-schemat.pdf + NN-*.svg
    python3 tools/draw_schemat_xiao.py --lang en   # -> docs/schematy/eplan-en/fx3u-xiao-schematic.pdf + NN-*.svg

Biblioteka: prywatna biblioteka schematów autora.
Stan wykonania (właściciel, 2026-12-05): 5 przewodów bez rezystorów i bramek — D1, D2, D3, GND, +3,3 V.
Ścieżka R → RX procesora przecięta; D2 przed cięciem (od IC1), D3 za cięciem (do RX procesora).
Źródła: docs/instrukcja/02-wezel-esp32c6.md (tor sygnału, zdjęcia), firmware/fx3u-node/main/plc_port.h (piny).
Dane bez pomiaru mają gwiazdkę (*).
"""
import sys
from pathlib import Path

import os  # noqa: E402
sys.path.insert(0, os.environ.get("SCHEMAT_EPLAN_LIB") or sys.exit(
    "Biblioteka schematu nie jest częścią repo: ustaw SCHEMAT_EPLAN_LIB. Gotowy PDF jest w docs/schematy/eplan/."))
import eplan_doc as D  # noqa: E402
import eplan_lib as L  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
EN = sys.argv[1:] == ["--lang", "en"]
if sys.argv[1:] and not EN:
    sys.exit("użycie: draw_schemat_xiao.py [--lang en]")
L.LANG = "en" if EN else "pl"
OUT = ROOT / "docs" / "schematy" / ("eplan-en" if EN else "eplan")
DATE = "2026-12-05"


def t(pl, en):
    """Napis w języku arkusza. Rysunek jest jeden; zmienia się tylko tekst."""
    return en if EN else pl


L.TB.update(date=DATE, author="Volodymyr Kyrieiev", project=t("FX3U – węzeł XIAO ESP32-C6 (fx3u-node)",
                                                              "FX3U – XIAO ESP32-C6 node (fx3u-node)"),
            project_sub=t("Podłączenie do portu programującego", "Connection to the programming port"),
            status=t("STAN WYKONANIA", "AS BUILT"),
            client=t("dom jednorodzinny", "single-family house"),
            client_addr=t("sterownik FX3U oświetlenia", "FX3U lighting controller"),
            place_note=t("wnętrze PLC", "in the PLC"))

doc = D.Doc("E", "xiao", OUT, t("fx3u-xiao-schemat", "fx3u-xiao-schematic"), author="Volodymyr Kyrieiev",
            title=t("FX3U – podłączenie XIAO ESP32-C6", "FX3U – XIAO ESP32-C6 connection"),
            subject=t("Stan wykonania: 5 przewodów", "As built: 5 wires"))

DEV = [
    ("-A1", "PLC", "P", t("Procesor PLC FX3U: TXD i RXD portu programującego (poziom 3,3 V*)",
                          "FX3U PLC CPU: TXD and RXD of the programming port (3.3 V level*)"),
     "Mitsubishi", "FX3U-48M*", t("istniejący", "existing")),
    ("-U1", "PLC", "P", t("Nadajnik-odbiornik RS-422 portu MINI-DIN (IC1 na płytce FX3U-IF)",
                          "RS-422 transceiver of the MINI-DIN port (IC1 on the FX3U-IF board)"),
     "", t("MAX3488ESA* (nadruk PCB)", "MAX3488ESA* (PCB marking)"), t("pinout jak SN65HVD32", "pinout as SN65HVD32")),
    ("-X1", "PLC", "P", t("Gniazdo MINI-DIN 8 portu programującego", "MINI-DIN 8 socket of the programming port"),
     "", "*", t("istniejące", "existing")),
    ("-A2", "NODE", "P", t("Węzeł Wi-Fi: firmware fx3u-node, UART1 RX = D1, UART0 RX = D2, TX = D3",
                           "Wi-Fi node: fx3u-node firmware, UART1 RX = D1, UART0 RX = D2, TX = D3"),
     "Seeed", "XIAO ESP32-C6", t("MAC w scripts/boards.txt", "MAC in scripts/boards.txt")),
    ("-W1", "NODE", "P", t("5 przewodów: D1, D2, D3, GND (skrętki do IC1), +3,3 V (od spodu płytki)",
                           "5 wires: D1, D2, D3, GND (twisted pairs to IC1), +3.3 V (bottom side of the board)"),
     "", t("przewód cienki", "thin wire"), t("bez rezystorów", "no resistors")),
]
for tag, fn, loc, desc, mfr, part, nt in DEV:
    doc.device(tag, fn, loc, desc, mfr, part, nt)


def blk(sh, tag, title, sub, x, y, w, h, **kw):
    g, pins = L.g_block(title, sub, w, h, **kw)
    D.place(sh, tag, g, pins, x, y)


def lab(sh, tag, x, y, anchor="end"):
    return D.tag_label(sh, tag, x, y, doc, anchor)


def plc_side(sh, cut_r=False):
    """Procesor -A1, nadajnik -U1, gniazdo -X1. Zwraca pozycje sieci."""
    blk(sh, "-A1", t("Procesor FX3U", "FX3U CPU"), t("port programujący", "programming port"), 30, 50, 46, 80,
        right=[("TXD", "TXD"), ("RXD", "RXD")])
    lab(sh, "-A1", 28, 54)
    blk(sh, "-U1", "IC1 MAX3488*", "pinout SN65HVD32, SOIC-8", 170, 50, 56, 80,
        left=[("D", "3 D"), ("R", "2 R")], right=[("Y", "Y 5"), ("Z", "Z 6"), ("B", "B 7"), ("A", "A 8")],
        top=[("VCC", "1 VCC")], bottom=[("GND", "4 GND")])
    lab(sh, "-U1", 168, 46)
    blk(sh, "-X1", "MINI-DIN 8", t("piny*", "pins*"), 290, 50, 34, 80, left=[("Y", "Y*"), ("Z", "Z*"), ("B", "B*"), ("A", "A*")])
    lab(sh, "-X1", 326, 46, "start")
    for p in ("Y", "Z", "B", "A"):
        D.wire(sh, [f"-U1:{p}", f"-X1:{p}"])
    sh.text(330, 98, t("→ kabel SC-09 → PC (GX)", "→ SC-09 cable → PC (GX)"), 2.2)
    # sieć D: TXD procesora -> D nadajnika (zawsze bez zmian)
    D.wire(sh, ["-A1:TXD", "-U1:D"])
    yD, yR = sh.pin("-U1:D")[1], sh.pin("-U1:R")[1]
    sh.text(85, yD - 1.5, t("sieć D (TX PLC)", "net D (PLC TX)"), 2.0)
    if not cut_r:
        D.wire(sh, ["-A1:RXD", "-U1:R"])
        sh.text(85, yR - 1.5, t("sieć R (RX PLC)", "net R (PLC RX)"), 2.0)
    x, y, _ = sh.pin("-U1:VCC")
    sh.line(x, y, x, y - 8)
    sh.text(x + 1.5, y - 9.5, t("+3,3 V PLC", "+3.3 V PLC"), 2.0)
    return yD, yR


# ------------------------------------------------------------------------------------------------ arkusz 3: wykonanie
def draw_con(sh, doc):
    yD, yR = plc_side(sh, cut_r=True)
    xC = 128.0                       # miejsce cięcia ścieżki R -> RXD
    x1, x3, x2 = 100.0, xC - 4, xC + 4   # D3 i D2 na samych końcach przeciętej ścieżki
    # sieć R: -U1 R -> D2 | cięcie | D3 -> RXD procesora
    D.wire(sh, ["-U1:R", (x2, yR)])
    D.wire(sh, ["-A1:RXD", (x3, yR)])
    sh.line(xC - 2.2, yR + 2.5, xC - 0.6, yR - 2.5)
    sh.line(xC + 0.6, yR + 2.5, xC + 2.2, yR - 2.5)
    sh.text(xC, yR - 5.5, t("cięcie ścieżki", "track cut"), 2.0, "middle")
    sh.text(xC + 12, yR - 1.5, t("sieć R (z MINI-DIN)", "net R (from MINI-DIN)"), 1.9)
    sh.text(85, yR - 1.5, "RX", 1.9)
    for x, y in ((x1, yD), (x3, yR), (x2, yR)):
        sh.dot(x, y)
    xg = sh.pin("-U1:GND")[0]
    blk(sh, "-A2", "XIAO ESP32-C6", t("firmware fx3u-node", "fx3u-node firmware"), 85, 200, 150, 32,
        top=[("D1", "D1", x1 - 85), ("D3", "D3", x3 - 85), ("D2", "D2", x2 - 85), ("GND", "GND", xg - 85),
             ("3V3", "3V3", 135.0)], right=[("USB", "USB-C")])
    lab(sh, "-A2", 83, 204)
    D.wire(sh, [(x1, yD), "-A2:D1"])
    D.wire(sh, [(x3, yR), "-A2:D3"])
    D.wire(sh, [(x2, yR), "-A2:D2"])
    D.wire(sh, ["-U1:GND", "-A2:GND"])
    sh.text(x1 - 1.5, 185, t("D1 GPIO1 (odbiór)", "D1 GPIO1 (receive)"), 1.9, "end")
    sh.text(x3 - 1.5, 160, "D3 TX", 1.9, "end")
    sh.text(x2 + 1.5, 160, "D2 RX", 1.9)
    sh.text(xg + 1.5, 160, "GND", 1.9)
    x33, y33, _ = sh.pin("-A2:3V3")
    sh.line(x33, y33, x33, y33 - 25)
    sh.text(x33 + 1.5, y33 - 26, t("+3,3 V PLC (płytka FX3U-IF, od spodu)*", "+3.3 V PLC (FX3U-IF board, bottom side)*"), 1.9)
    xu, yu, _ = sh.pin("-A2:USB")
    sh.line(xu, yu, xu + 12, yu)
    sh.text(xu + 14, yu + 0.8, t("serwis: łączy 3V3 USB z 3,3 V PLC (ryzyko niezmierzone*)",
                                 "service: connects USB 3V3 to PLC 3.3 V (risk not measured*)"), 1.9)
    sh.text(70, 195, t("-W1 5 przewodów", "-W1 5 wires"), 1.9)
    sh.mark("-W1", 70, 195)
    D.note(sh, 262, 150, t([
        "STAN WYKONANIA: 5 przewodów, bez rezystorów i bramek.",
        "Ścieżka R → RX procesora przecięta.",
        "D2 słucha R przed cięciem (zapytania z MINI-DIN).",
        "D3 steruje RX procesora za cięciem: przekazanie D2 → D3",
        "i własne zapytania węzła.",
        "Węzeł wyłączony albo w resecie: MINI-DIN nie działa.",
        "Powrót do oryginału: połączyć cięcie, odlutować D3.",
        "D6 (GPIO16) nie łączyć: ROM nadaje tu przy starcie.",
    ], [
        "AS BUILT: 5 wires, no resistors and no gates.",
        "Track R → CPU RX is cut.",
        "D2 listens to R before the cut (requests from MINI-DIN).",
        "D3 drives the CPU RX after the cut: relay D2 → D3",
        "and the own requests of the node.",
        "Node off or in reset: MINI-DIN does not work.",
        "Back to the original: connect the cut, unsolder D3.",
        "Do not connect D6 (GPIO16): the ROM transmits here at start-up.",
    ]), 2.1, 3.4)


doc.page("title", t("Strona tytułowa", "Title page"), "DOC", "DOC", D.title_page(
    rows=t([("Obiekt", "Dom, sterowanie oświetleniem, sterowniki FX3U (PLC1, PLC2)"),
            ("Zakres", "Węzeł XIAO ESP32-C6 na płytce FX3U-IF portu programującego"),
            ("Firmware", "firmware/fx3u-node (ESP-IDF), piny: D1 = GPIO1, D2 = GPIO2, D3 = GPIO21"),
            ("Funkcje", "=PLC istniejący sterownik, =NODE dodany węzeł Wi-Fi; miejsce +P = wnętrze PLC"),
            ("Stan", "wykonane i działa (PLC1, PLC2): 5 przewodów, bez rezystorów i bramek"),
            ("Data", DATE), ("Opracował", "Volodymyr Kyrieiev"), ("Sprawdził", "")],
           [("Object", "House, lighting control, FX3U PLCs (PLC1, PLC2)"),
            ("Scope", "XIAO ESP32-C6 node on the FX3U-IF board of the programming port"),
            ("Firmware", "firmware/fx3u-node (ESP-IDF), pins: D1 = GPIO1, D2 = GPIO2, D3 = GPIO21"),
            ("Functions", "=PLC existing controller, =NODE added Wi-Fi node; location +P = in the PLC"),
            ("Status", "built and in operation (PLC1, PLC2): 5 wires, no resistors and no gates"),
            ("Date", DATE), ("Drawn", "Volodymyr Kyrieiev"), ("Checked", "")]),
    notes=t(["Ścieżka R → RX procesora przecięta: D2 przed cięciem, D3 za cięciem.",
             "Węzeł zasilany 3,3 V z płytki PLC. USB-C łączy oba źródła 3,3 V: prąd niezmierzony*; praktyka: tylko na czas zapisu.",
             "Punkt +3,3 V, piny MINI-DIN, typ PLC i IC1 (nadruk PCB), poziom 3,3 V CPU: bez pomiaru, gwiazdka (*)."],
            ["Track R → CPU RX is cut: D2 before the cut, D3 after the cut.",
             "The node gets 3.3 V from the PLC board. USB-C connects the two 3.3 V sources: current not measured*; "
             "practice: only during a write.",
             "+3.3 V point, MINI-DIN pins, PLC and IC1 type (PCB marking), CPU 3.3 V level: not measured, asterisk (*)."]),
    sub=t("Podłączenie XIAO ESP32-C6 do portu programującego FX3U", "XIAO ESP32-C6 connection to the FX3U programming port"),
    status=t("STAN WYKONANIA", "AS BUILT")))
doc.page("toc", t("Spis arkuszy", "Table of sheets"), "DOC", "DOC", D.toc_page)
doc.page("polaczenie", t("Połączenie wykonane: 5 przewodów", "Connection as built: 5 wires"), "NODE", "P", draw_con)
doc.page("dev", t("Lista aparatów", "Device list"), "DOC", "DOC", D.device_page)

if __name__ == "__main__":
    doc.build()
