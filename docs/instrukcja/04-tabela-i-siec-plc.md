# Tabela powiązań i synchronizacja między PLC

[English](../manual/04-table-and-plc-network.md) · **Polski** <!-- tylko-md -->

Tabela powiązań mówi, co robi każde kliknięcie. Jest danymi w PLC, nie kodem. Zmiana tabeli nie wymaga
nowego programu ani zatrzymania PLC. Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Dwa rodzaje powiązań](#1-dwa-rodzaje-powiązań)
- [2. Zapis tabeli do PLC (zmiana w locie)](#2-zapis-tabeli-do-plc-zmiana-w-locie)
- [3. Format wiersza w PLC](#3-format-wiersza-w-plc)
- [4. Synchronizacja stanu między PLC (ESP-NOW)](#4-synchronizacja-stanu-między-plc-esp-now)
- [5. Powiązania z WLED](#5-powiązania-z-wled)
<!-- /SPIS -->

---

## 1. Dwa rodzaje powiązań

| Rodzaj | Przykład | Kto wykonuje |
|---|---|---|
| **W tej samej szafie** (sekcja `plc`) | Przycisk X10, 1x → grupa Y4, Y5, Y6 w tym samym PLC | PLC (interpreter tabeli). Działa bez węzła. |
| **Między szafami** (sekcja `links`) | Przycisk w PLC1, długie → wyłącz strefy w PLC2 | Węzły przez ESP-NOW. Działa bez brokera i bez HA. |
| **Z WLED** | Przycisk X23, 2x → przełącz taśmę LED | Home Assistant przez MQTT. |

Wszystkie powiązania edytujesz w jednym miejscu: panel HA **Powiązania**.

## 2. Zapis tabeli do PLC (zmiana w locie)

![Tabela powiązań: droga zapisu i ESP-NOW](img/tabela-synchronizacja.svg)

1. Zmień wiersze w panelu **Powiązania**, zakładka **Przyciski (PLC)**. Kliknij **Zapisz i wyślij**.
2. HA buduje osobną tabelę dla każdej stacji, podpisuje ją (ECDSA P-256) i publikuje jako retained
   `fx3u/<stacja>/links/table`. Wersja zawsze rośnie.
3. Węzeł sprawdza podpis (klucz tabeli z HA albo klucz wydań), nazwę stacji w sekcji `plc` i wersję.
   Starszą albo równą wersję odrzuca.
4. Węzeł zapisuje 192 słowa do strefy przejściowej D400..D591 (6 paczek po 32 słowa). PLC pracuje dalej (RUN).
5. Węzeł czyta strefę przejściową z powrotem i porównuje ją słowo po słowie.
6. Węzeł zapisuje jedną ramką zatwierdzenie D592..D594: suma, wersja, epoka RUN.
7. PLC w jednym skanie kopiuje strefę do D206..D397, ustawia nagłówek i zeruje D593.
8. PLC liczy sumę tabeli przez 192 skany (ok. 0,4 s). W tym czasie D621 = 1 i działa praca 1:1.
9. Węzeł czyta nagłówek, całą tabelę i D621. Wynik trafia do HA (`links/result`), np.
   „tabela PLC ver 23, D621=3 (zapis)”.

Czas od odbioru tabeli do D621 = 3: 1,8 s (PLC1) i 1,9 s (PLC2), pomiar 2026-12-03. Przyciski działają
w tym czasie. Kliknięcie w czasie liczenia sumy wykona się w pracy 1:1.

**Ochrona przed błędem:**

- błąd odczytu, utrata połączenia, STOP albo zmiana epoki w trakcie → cała transakcja od początku;
- 3 nieudane próby → wpis w logu i przerwa 60 s, potem nowa próba od sprawdzenia nagłówka i obrazu;
  gdy zginęła odpowiedź na zatwierdzenie, PLC mógł już przyjąć nową tabelę — węzeł to sprawdza;
- co 10 min i po każdym RUN węzeł porównuje całą tabelę w PLC i naprawia ją.

## 3. Format wiersza w PLC

Wiersz r = 24·(t − 1) + b (t = typ kliknięcia 1..4, b = przycisk 0..23). Dwa słowa na wiersz:

| Słowo | Bity | Znaczenie |
|---|---|---|
| D206 + 2r | 0..15 | Strefy 0..15 |
| D207 + 2r | 0..7 | Strefy 16..23 |
| D207 + 2r | 8..9 | Akcja: 0 przełącz, 1 włącz, 2 wyłącz, 3 grupa |
| D207 + 2r | 10..14 | Strefa odniesienia (tylko grupa) |

Maska 0 = wiersz pusty. 96 wierszy = 192 słowa. Nagłówek D202 = 18008 („FX”), D203 = wersja 16-bit
(tabela w MQTT ma osobny licznik 32-bit), D204 = NOT wersja, D205 = suma.

## 4. Synchronizacja stanu między PLC (ESP-NOW)

Każdy węzeł:

1. Czyta z PLC okno statusu D24..D41 (przerwa 100 ms między obiegami).
2. Rozsyła ramkę **STATE** (72 B) przez ESP-NOW: nazwa stacji, licznik startów, numer ramki, epoka, wiek
   ostatniej zmiany, 8 słów lampek wirtualnych. Ramka ma znacznik HMAC-SHA256 (16 B) z kluczem `link_key`.
3. Powtarza ramkę co 2 s bez zmian, od razu po zmianie.

Inny węzeł po odbiorze:

- sprawdza podpis i numer ramki (ochrona przed powtórzeniem starej ramki);
- wpisuje kopię lampek do swojego PLC (D48 + 8·s);
- dla wierszy „między szafami”: zmiana lampki nadawcy → żądanie ON/OFF w swoim PLC (D36..D39).

| Reguła | Dlaczego |
|---|---|
| Zmiana starsza niż 3 s = nowa baza, bez akcji | Po restarcie albo przerwie radia stara zmiana nie przełącza światła. |
| Cisza dłuższa niż 3,5 s = nowa baza | To samo po utracie zasięgu. |
| Sygnatura D35 ≠ 22099 → węzeł nie pisze do PLC | PLC w STOP albo z innym programem. |
| Słowa żądania puste, a D40 bez zmiany → do 2 powtórzeń. Słowa nadal ustawione po 1 s → koniec czekania | PLC nie przyjął żądania albo nie skanuje. |

Akcje między szafami: **przełącz**, **włącz**, **wyłącz**, **śledź** (strefa ma stan lampki nadawcy).

**Warunek radia:** wszystkie węzły muszą pracować na jednym kanale 2,4 GHz (jeden punkt dostępu albo
punkty na tym samym stałym kanale). Ramki ESP-NOW idą bezpośrednio między węzłami, bez brokera.
Praca przy wyłączonym routerze nie była jeszcze sprawdzona.

## 5. Powiązania z WLED

WLED nie ma węzła. Te wiersze wykonuje Home Assistant:

| Kierunek | Jak działa |
|---|---|
| PLC → WLED | Zmiana lampki wirtualnej (`fx3u/<st>/vbits`) → polecenie JSON na `wled/<id>/api`: przełącz, włącz, wyłącz, preset, efekt, cykl presetów. |
| WLED → PLC | Przycisk WLED (`wled/<id>/button/<n>`: short, long, double) → `fx3u/<st>/cmd/zone/NN` ON/OFF. |

Kliknięcia w czasie startu HA przepadają: pierwszy obraz lampek po starcie jest bazą, nie zmianą.
Powiązania PLC ↔ PLC działają wtedy dalej.
