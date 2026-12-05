# Logika programu PLC

[English](../manual/03-plc-logic.md) · **Polski** <!-- tylko-md -->

Program PLC powstaje z generatora w Pythonie. Generator czyta konfigurację stacji i tworzy program
drabinkowy (IL). PLC1 i PLC2 mają ten sam kod z interpreterem tabeli; różnią się tylko dane. Generator
obsługuje też stację bez interpretera (stałe przypisania, np. PLC3). Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Droga od przycisku do lampy](#1-droga-od-przycisku-do-lampy)
- [2. Klasyfikator kliknięć](#2-klasyfikator-kliknięć)
- [3. Akcje wiersza tabeli](#3-akcje-wiersza-tabeli)
- [4. Żądania z zewnątrz](#4-żądania-z-zewnątrz)
- [5. Praca awaryjna 1:1](#5-praca-awaryjna-11)
- [6. Słowa kontrolne](#6-słowa-kontrolne)
- [7. Auto-wyłączenie](#7-auto-wyłączenie)
- [8. Źródła programu](#8-źródła-programu)
<!-- /SPIS -->

---

## 1. Droga od przycisku do lampy

![Logika programu PLC](img/logika-plc.svg)

| Krok | Urządzenia PLC | Opis |
|---|---|---|
| 1. Wejście | X0..X27 | Przycisk dzwonkowy, 24 V DC. Numeracja ósemkowa. |
| 2. Bit pośredni | M (z mapy wejść) | Każde X ma swój bit M. Dalsza logika czyta tylko M, nigdy X. Zmiana okablowania = zmiana jednej linii mapy. |
| 3. Klasyfikator | timery 100 ms | Rozpoznaje 1x, 2x, 3x i kliknięcie długie. |
| 4. Lampka wirtualna | M512 + 128·s + 32·(t−1) + b | Jeden bit na przycisk b i typ kliknięcia t w stacji s. Zmienia stan po każdym kliknięciu. |
| 5. Wiersz tabeli | D206..D397 | Mówi, które strefy zmienić i jak. Rozdział [04-tabela-i-siec-plc.md](04-tabela-i-siec-plc.md). |
| 6. Bit stanu strefy | M364..M387 | Strefa z = bit M(364 + z). Przyciski, HA i inne PLC zmieniają ten bit. |
| 7. Wyjście | Y0..Y27 | `LD M(364+z)` → `OUT Y`. Jedna cewka na każde Y. |

## 2. Klasyfikator kliknięć

| Typ | Kod t | Jak rozpoznać |
|---|---|---|
| Pojedyncze (1x) | 1 | Jedno naciśnięcie, potem 400 ms ciszy |
| Podwójne (2x) | 2 | Dwa naciśnięcia, przerwa między nimi krótsza niż 400 ms |
| Potrójne (3x) | 3 | Trzy lub więcej naciśnięć z przerwami krótszymi niż 400 ms |
| Długie | 4 | Przytrzymanie 2 s (zgłoszone w czasie trzymania) |

Progi są wspólne dla wszystkich przycisków (`WINDOW` i `LONG_PRESS` w konfiguracji stacji). Klasyfikator
sprawdzono na fizycznym przycisku. Każde następne naciśnięcie liczy okno 400 ms od nowa. Kliknięcie
krótkie jest gotowe 400 ms po ostatnim zwolnieniu przycisku.

## 3. Akcje wiersza tabeli

| Akcja | Kod | Wynik dla stref z maski |
|---|---|---|
| Przełącz | 0 | Każda strefa zmienia stan. |
| Włącz | 1 | Wszystkie strefy ON. |
| Wyłącz | 2 | Wszystkie strefy OFF. |
| Grupa | 3 | Strefa odniesienia ON → wszystkie OFF. Strefa odniesienia OFF → wszystkie ON. |

Kliknięcie długie ma tylko akcje **Włącz** i **Wyłącz**. Przykład: długie kliknięcie przy wyjściu
wyłącza całe piętro.

PLC wykonuje jeden wiersz w jednym skanie (ok. 2 ms). Gdy kilka kliknięć czeka, wiersze wykonują się
w kolejnych skanach, w kolejności numeru wiersza.

## 4. Żądania z zewnątrz

| Słowa | Kto pisze | Znaczenie |
|---|---|---|
| D36..D37 | węzeł | Żądanie ON stref 0..23 (bit = strefa) |
| D38..D39 | węzeł | Żądanie OFF stref 0..23 |
| D40 | PLC | Licznik: +1 w każdym skanie z niezerowym żądaniem |
| D88..D95 | węzeł | Przełączenie lampki wirtualnej (test kliknięcia bez przycisku) |

PLC czyta żądania w każdym skanie i zeruje je. Gdy ON i OFF dotyczą tej samej strefy w tym samym skanie,
**OFF wygrywa**. Żądanie z czasu STOP nie działa: przy starcie (M8002) PLC zeruje D36..D39.

## 5. Praca awaryjna 1:1

Gdy **D621 ≠ 3** (brak tabeli, zły nagłówek, suma niezgodna albo suma jeszcze liczona po zmianie tabeli),
kliknięcie 1x przełącza strefę o numerze przycisku (przycisk 5 → strefa 5). Ważna tabela z pustym
wierszem nic nie robi dla tego kliknięcia. Inne typy kliknięć nic nie robią. Światło działa także bez węzła,
bez Wi-Fi i bez HA. Węzeł sam odtwarza tabelę po powrocie.

| D621 | Znaczenie |
|---|---|
| 3 | Nagłówek poprawny i suma zgodna. PLC używa tabeli. |
| 1 | Nagłówek poprawny, suma niezgodna albo jeszcze liczona (192 skany po zmianie). Praca 1:1. |
| 0 | Brak tabeli albo zły nagłówek. Praca 1:1. |

## 6. Słowa kontrolne

| Słowa | Znaczenie |
|---|---|
| D24..D31 | Obraz własnych lampek wirtualnych (2 słowa na typ kliknięcia) |
| D32..D33 | Obraz wyjść Y0..Y27 |
| D34 | Epoka: rośnie przy każdym przejściu w RUN |
| D35 | Sygnatura programu 22099. 0 = STOP albo program bez tej logiki. Węzeł pisze tylko przy 22099. |
| D41 | Możliwości programu: bit 0 skrzynka zegara, bit 1 lampki wirtualne, bit 2 tabela powiązań |
| D48 + 8·s | Kopia lampek wirtualnych stacji s (pisze węzeł) |
| D80..D87 | Skrzynka zegara: data i godzina z NTP, PLC wykonuje `TWR` |
| D200 | Epoka w pamięci podtrzymywanej: +1 przy każdym RUN (M8002), kopia w D34 |
| D202..D205 | Nagłówek tabeli: znacznik, wersja 16-bit, NOT wersja, suma |

## 7. Auto-wyłączenie

Każda strefa może mieć opcję „wyłącz po N godzinach ciągłej pracy” (`AUTO_OFF_HOURS`). Licznik działa
w PLC, więc działa także bez sieci. Domyślnie opcja jest wyłączona.

## 8. Źródła programu

| Źródło | Kiedy | Uwaga |
|---|---|---|
| Generator (`stations/config.py` → `tools/build_station.py` → CSV) | Normalna praca | Nazwy stref, przycisków i pomieszczeń też są w konfiguracji. |
| Projekt GX Works2 (`.gxw`) | Zmiana ręczna w GX | Prywatna wtyczka `gxw_tool.py` czyta `.gxw` bez GX (nie ma jej w publicznym repo). |

Każde źródło idzie do PLC tak samo: przez podpisane wydanie (rozdział
[06-wgrywanie-i-aktualizacje.md](06-wgrywanie-i-aktualizacje.md)). Przed wydaniem możesz sprawdzić
program w symulatorze offline (skan po skanie).
