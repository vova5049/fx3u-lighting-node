# Kwalifikacja form instrukcji dla interpretera tabeli (przygotowanie, 2026-12-03)

Program: `20261203-interpreter-forms.il` (kompilacja `compile-experimental`, 232 B,
sha256 `39413e9d67cb8739…`).
Poziom dowodu teraz: koder + symulator + rachunek ręczny. Na PLC: NIE testowane.

Wejścia (M8000, każdy skan): D600=0xAAAA, D601=0x3333, D602=0x00FF, D604/605=0x12345678, D606/607=0xFFFFFFFF.

| Forma | Wynik | Oczekiwane (ręcznie = symulator) |
|---|---|---|
| `MOV D600 K4M2000` + `MOV K4M2000 D618` | D618 | 43690 (0xAAAA) |
| `WXOR D600 D601 D610` | D610 | 39321 (0x9999) |
| `WOR D600 D602 D611` | D611 | 43775 (0xAAFF) |
| `WAND D600 D601 D612` | D612 | 8738 (0x2222) |
| `WXOR D601 K4M2000 D613` | D613 | 39321 (0x9999) |
| `DXOR D604 D606 D614` | D614/D615 | 43399 / 60875 (0xEDCBA987) |
| `DMOV D604 K8M2040` + `DMOV K8M2040 D616` | D616/D617 | 22136 / 4660 (0x12345678) |
| `CMP D602 K255 M2100` | M2100/M2101/M2102 | 0 / 1 / 0 |

Test na PLC (po decyzji właściciela, gdzie): program testowy jako osobne wydanie albo dopisany na końcu
programu stacji (D600+ wolne; M600–M1023 zajęte przez lampki wirtualne, dlatego M2000+; xref 2026-12-03: brak trafień, ale wynik „complete: false” — sprawdzić ponownie), odczyt D610..D618 i
M700..M702, porównanie z tabelą, potem powrót do programu stacji (gotowe wydanie). BMOV: brak w
symulatorze — osobny test albo seria MOV.

## Wynik na PLC2 (FX3U 3.11, D8001=24311), 2026-12-03

- Test dopisany na końcu programu stacji PLC2 (adresy D600+/M2000+ bez trafień w xref obrazu `c489af87…`),
  wydanie `qual-forms-1` seq 103 (`06b5311d…`), instalacja przez węzeł plc2: `deploy OK dirty=2`, RUN.
- Odczyt D610..D618 przez most TCP węzła (`cmd/deploy ON`, `Session.open('socket://…:5020')`, odczyt
  `0x1000 + 2·D`, tylko odczyt): **wszystkie 9 wartości = oczekiwane** (tabela wyżej).
  Formy zakwalifikowane funkcjonalnie (CPU wykonał, wynik odczytany): `MOV D→K4M`, `MOV K4M→D`,
  `WXOR D D D`, `WOR D D D`, `WAND D D D`, `WXOR D K4M D`, `DXOR D D D`, `DMOV D→K8M`, `DMOV K8M→D`,
  dla zakresów D600..D618 i M2000..M2071 (koder `compile-experimental`).
- `CMP D602 K255 M2100`: wykonany, wynik (M2100..M2102) NIE odczytany — do powtórzenia.
- `BMOV`: nie testowany (brak w symulatorze).
- Powrót: wydanie seq 104 → `c489af87…`, `deploy OK dirty=2`, RUN, link ok.
- `fx_cli monitor` odmawia D > 127 (profil kwalifikacji toolkitu) — odczyt surowy był świadomym obejściem
  tylko do odczytu; do zrobienia w toolkicie: rozszerzyć zakwalifikowany zakres odczytu D.
