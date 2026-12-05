# Moduł: XIAO ESP32-C6 wewnątrz FX3U — podsłuch portu programującego przez Wi-Fi

> **Stan wykonania (2026-12-05):** węzeł jest połączony 5 przewodami bez rezystorów i bramek: D1 (sieć D), D2 (sieć R
> przed cięciem), D3 (RX procesora za cięciem), GND, 3,3 V z płytki PLC. Analiza poniżej (rezystory, bramka AND,
> osobne 5 V) jest historią decyzji. Aktualny schemat: `docs/schematy/eplan/fx3u-xiao-schemat.pdf`.


Status (historyczny, 2026-11-07): **analiza + firmware RX-only (host-test, kompilacja).** Żadnego pomiaru ani
ingerencji w płytkę jeszcze nie wykonano.

Pliki modułu:

| Plik | Zawartość |
|---|---|
| `README.md` (ten) | weryfikacja założeń wejściowych, decyzje, rollback |
| [`pomiary.md`](pomiary.md) | mapa punktów pomiarowych + checklista multimetr/oscyloskop, PASS/FAIL |
| [`podlaczenie.md`](podlaczenie.md) | warianty podłączenia (A/B), dopasowanie poziomów, analiza zasilania XIAO |
| [`../../../firmware/xiao-sniffer/`](../../../firmware/xiao-sniffer/) | firmware RX-only: dwa kanały UART → dekoder ramek → HTTP/JSON |

Poziomy pewności w tym module: **[DOK]** potwierdzone dokumentacją producenta (cytat/numer),
**[REPO]** potwierdzone wcześniej na sprzęcie w tym repo (ścieżka do dowodu),
**[HIP]** hipoteza — wymaga pomiaru, **[DEC]** decyzja projektowa z uzasadnieniem.

## 1. Weryfikacja założeń wejściowych względem dokumentacji

| Założenie wejściowe | Wynik | Źródło / uwagi |
|---|---|---|
| Pinout SN65HVD32 SOIC-8: 1 VCC, 2 R, 3 D, 4 GND, 5 Y, 6 Z, 7 B, 8 A | **Potwierdzone [DOK]** | TI SLLS665, Fig. 6-1 „D Package 8-Pin SOIC Top View” |
| Zasilanie 3,0–3,6 V | **Potwierdzone [DOK]** | Recommended VCC 3–3,6 V; abs. max VCC −0,3…6 V |
| D toleruje 5 V | **Potwierdzone [DOK]**, doprecyzowane | abs. max VI(D, DE, RE) −0,5…**7 V**; VIH min **2 V**, VIL max **0,8 V**. Więc procesor PLC *może* sterować D z 5 V — pomiar obowiązkowy |
| R to cyfrowe wyjście | **Potwierdzone i zaostrzone [DOK]** | HVD32 **nie ma RE/DE** — R jest *zawsze* aktywnym wyjściem push-pull (VOH ≥ 2,4 V przy −8 mA, VOL ≤ 0,4 V przy 8 mA). Nie da się go „wyłączyć” — każde wstrzyknięcie TX z XIAO wymaga rozdzielenia toru |
| — (brak w założeniach wejściowych) | **Nowe [DOK]** | Receiver failsafe: przy otwartej/zwartej/bezczynnej magistrali **R = stan wysoki** (§8.3.4). Bez SC-09 linia RX procesora PLC stoi więc w idle-high, co jest istotne dla wariantu B |
| — (brak w założeniach wejściowych) | **Nowe [DOK]** | Driver HVD32 też jest zawsze włączony (brak DE): Y/Z są ciągle sterowane z D |
| VP32 = SN65HVD32DR | **Przyjęte [HIP→DOK]** | Wg TI package marking; **nadruk na fizycznym układzie trzeba odczytać lupą** (punkt P0 w `pomiary.md`). PCB opisuje MAX3488ESA — pinout MAX3488 jest tożsamy (VCC/R/D/GND/Y/Z/B/A), więc mapa pomiarowa się nie zmienia |
| XIAO: D1=GPIO1, D2=GPIO2, D6=GPIO16 TX, D7=GPIO17 RX | **Potwierdzone [DOK]** | Seeed wiki, tabela pinów |
| Komunikaty boot na UART0 | **Potwierdzone [DOK]** | Espressif: U0TXD/U0RXD = GPIO16/GPIO17 domyślnie, UART0 „typically used for download and log printing” → **D6/D7 nie podłączamy do PLC** |
| — | **Nowe [DOK]** | D0/D1 = GPIO0/GPIO1 to też piny XTAL_32K_P/N (XIAO nie ma kwarcu 32 kHz na tych padach — schemat v1.0). Strapping ESP32-C6: GPIO8, GPIO9, GPIO15, MTMS, MTDI — **D1/D2 nie są strapping** → stan PLC nie wpłynie na boot XIAO |
| — | **Nowe [DOK]** | GPIO3 (zasilanie przełącznika RF) i GPIO14 (wybór anteny) są zajęte wewnętrznie — nie używać |
| Pin 3V3 XIAO to WYJŚCIE | **Potwierdzone i rozszerzone [DOK]** | Seeed: „3V3_OUT, Power Output”. Schemat v1.0: przetwornica **SGM6029CYG/TR** (synchroniczny buck). Datasheet SGM6029: **Output Discharge** — po wyłączeniu podłącza **4 Ω** między VOUT a GND; przełącznik górny P-MOS ma diodę body SW→VIN. Szczegóły i wniosek: `podlaczenie.md` §3 |
| Espressif: źródło 3,3 V ≥ 500 mA | **Potwierdzone [DOK]** | Schematic checklist: „output current is no less than 500 mA” |
| Parametry UART nieznane, nie przyjmować 9600 7E1 | **Częściowo już ustalone [REPO]** | Pomiar własny: przez SC-09 na COM6 potwierdzono **7E1**, start **9600**; GX po ENQ/ACK **negocjuje 115200**. Strona logiczna (polaryzacja na D/R) nadal **[HIP]**, ale po stronie TTL przed transceiverem UART jest standardowo idle-high — do potwierdzenia oscyloskopem |
| Pinout MINI-DIN, zasilanie z portu | **Nie ustalone** | Źródła internetowe są sprzeczne; zasilanie SC-09 z portu PLC to **[HIP]** — do pomiaru (P9) |

## 2. Najważniejsze wnioski spoza założeń wejściowych

1. **PLC na porcie programującym jest wyłącznie stroną odpowiadającą [REPO].** Sam z siebie
   nic nie nadaje: każda ramka danych to odpowiedź na żądanie PC (ENQ → ACK, STX…ETX).
   „Odczyt bez wysyłania czegokolwiek do PLC” oznacza więc **pasywny podsłuch cudzej sesji**
   (GX, dawny panel web (poza repo) przez SC-09, `python -m fx3u watch`). Bez aktywnego klienta
   na SC-09 sniffer zobaczy ciszę — to nie jest błąd.
2. **Trzeba podsłuchiwać oba kierunki.** Sam TX PLC (sieć D) daje odpowiedzi bez kontekstu.
   Dopiero para żądanie (sieć R, czyli RX procesora) + odpowiedź (D) daje „adres → wartość”.
   Firmware ma dwa niezależne kanały RX. Oba są wysokoimpedancyjne, więc bez konfliktu wyjść.
3. **Prędkość się zmienia w trakcie sesji [REPO].** GX zaczyna od 9600, a potem przełącza na 115200;
   nasz klient zostaje przy 9600. Firmware ma tryb auto-baud na liście
   9600/19200/38400/57600/115200 w 7E1 (wybór po poprawnych ramkach, nie po „braku błędów”).
4. **Pierwsza iteracja jest elektrycznie wykonalna bez cięcia ścieżek**: dwa odczepy
   wysokoimpedancyjne (przez rezystory szeregowe) na pinach 2 i 3 HVD32 + GND. MINI-DIN
   i SC-09 działają dalej bez zmian. Rollback = odlutowanie dwóch przewodów.
5. **Zasilanie XIAO z szyny 3,3 V PLC: obecnie nie ma bezpiecznej drogi [DEC].** Pin `3V3`
   odpada (backfeed przez przetwornicę, konflikt z USB). Droga przez pad 5V prawdopodobnie daje
   < 3,0 V przez diodę Schottky'ego D3 na XIAO (`podlaczenie.md` §3). XIAO ma własne zasilanie 5 V;
   ewentualny powrót do 3,3 V PLC tylko po teście na stole i pomiarach P7/P8.

## 3. Decyzje (z uzasadnieniem)

| # | Decyzja | Dlaczego |
|---|---|---|
| D1 | Iteracja 1 = RX-only, dwa kanały: `RX_PLC_TX` ← sieć D (pin 3), `RX_PLC_RX` ← sieć R (pin 2) | Spełnia warunek sukcesu z założeń wejściowych (ramki z FX3U po Wi-Fi, nic nie wysyłamy do PLC) i daje pełne transakcje. Zero konfliktu wyjść |
| D2 | Piny XIAO: **D1/GPIO1 = RX z sieci D**, **D2/GPIO2 = RX z sieci R**; D6/D7 niepodłączone | Zgodnie z założeniami wejściowymi; GPIO1/2 nie są strapping i nie niosą logów ROM. UART0 i UART1 przez GPIO matrix |
| D3 | Każdy odczep przez **rezystor szeregowy 4,7 kΩ** blisko punktu lutowania + pomiar poziomu przed podłączeniem | Ogranicza prąd do diod ESD ESP32 (gdy XIAO bez zasilania: ≈(3,3−0,5)/4,7k ≈ 0,6 mA; gdy D ma 5 V przy zasilonym XIAO: ≈0,3 mA) do < 1 mA — pomijalne dla wyjścia 8 mA; przy 115200 bd RC z ~10 pF wejścia (~47 ns) jest pomijalne w stosunku do 8,7 µs bitu |
| D4 | Jeśli sieć D ma 5 V: dzielnik **4,7 kΩ / 6,8 kΩ** (≈2,96 V) zamiast samego rezystora | ESP32-C6 nie deklaruje tolerancji 5 V (brak w dokumentacji = nie zakładamy). 2,96 V < VDD XIAO także przy niższym zasilaniu i > VIH (0,75·VDD ≈ 2,5 V) [DEC] |
| D5 | **TX z XIAO fizycznie nieobecny w iteracji 1** (brak przewodu). Firmware: `static_assert`, UART1 bez TX, U0TXD odpięty od GPIO16 po `begin()`, kontrola `GPIO_ENABLE_REG` z zatrzymaniem przy niezgodności | Najsilniejsza gwarancja „bez wysyłania do PLC”: software nie może nadać po przewodzie, którego nie ma. Uwaga: rdzeń 3.3.12 **sam** podpina U0TXD do GPIO16 przed `setup()`, stąd jawne odpięcie i kontrola rejestru |
| D6 | Iteracja 2 (TX): wstrzyknięcie przez bramkę AND (74LVC1G08, zasilana z PLC) między R a RX procesora; XIAO steruje wejściem B **przez bufor open-drain 74LVC1G07** zasilany z 3V3 XIAO, pull-up B do 3,3 V PLC | UART idle = 1, więc AND przepuszcza zero z dowolnego źródła. Bez bufora niezasilony XIAO ściągałby B przez diodę ESD poniżej VIH, a RX procesora stałby w stanie break. Bufor LVC z I_off przy VCC=0 jest wysoką impedancją, więc pull-up trzyma B=1 i układ = oryginał. Wymaga rozdzielenia toru → **osobne GO** |
| D7 | Zasilanie na stole: USB-C z laptopa (najlepiej na baterii, patrz masy w `pomiary.md`); w PLC w iteracji 1: osobny zasilacz 5 V → dioda Schottky'ego → pad 5V XIAO. **Serwis przez USB-C tylko po odłączeniu zasilania zewnętrznego** albo kablem USB z przeciętym VBUS | Zgodne z dokumentacją Seeed. Pad 5V **to ten sam węzeł co VBUS USB-C** (schemat), więc zewnętrzne 5 V przy wpiętym kablu zasila wstecznie port hosta. Dioda chroni tylko zasilacz, nie host |
| D8 | „3,3 V PLC → idealna dioda → pad 5V XIAO” = **[HIP], prawdopodobnie niewykonalne** | Schemat XIAO: między VBUS a +5V jest dioda Schottky'ego D3 (MBR…). Przy 3,25 V wejścia i ~0,3–0,45 V spadku SGM6029 dostaje ~2,8–2,95 V, czyli wyjście < 3,0 V (minimum ESP32-C6), z ryzykiem brown-out przy Wi-Fi. Jedyną drogą jest test na stole (zasilacz lab. 3,15 V na pad 5V, pomiar 3V3 przy Wi-Fi TX). Do tego czasu **zasilanie z 3,3 V PLC jest zablokowane**; preferencja użytkownika niespełniona z powodów elektrycznych |
| D9 | Wi-Fi tylko w LAN: HTTP/JSON read-only; strumień TCP domyślnie wyłączony (`FX_ENABLE_TCP`) | Założenie projektu: brak ekspozycji w Internecie, brak buforowanych komend (nie ma żadnych komend). Świadome braki: brak uwierzytelnienia, mDNS, hasło Wi-Fi jawnie we flashu — akceptowalne dla danych tylko do odczytu w zaufanym LAN |
| D10 | Firmware: Arduino-ESP32 3.3.12 + arduino-cli 1.5.1, FQBN `esp32:esp32:XIAO_ESP32C6` (te same piny co `l47-track`) | Toolchain już kwalifikowany na tej samej płytce w innym projekcie; parser jako czysty C++ testowany na hoście |

## 4. Rollback do oryginalnego SC-09

Iteracja 1 nie zmienia toru sygnałowego, tylko dokłada dwa wejścia wysokoimpedancyjne i GND:

1. Wyłączyć PLC. Odlutować 3 przewody (D-tap, R-tap, GND) — albo przeciąć je przy XIAO,
   jeśli zostały na płytce rezystory 4,7 kΩ (pozostawione samotne rezystory z wiszącym końcem nie wpływają na tor).
2. Kontrola: ciągłość pin 3 HVD32 ↔ procesor i pin 2 ↔ procesor bez zmian (P3/P4 z `pomiary.md`).
3. Test funkcjonalny: `python -m fx3u status --port COM6` (read-only) przez SC-09 → odpowiedź CPU.

Iteracja 2 (bramka AND) ma rollback = zworka przywracająca bezpośrednie R→RX. Projektujemy ją
w postaci zworki 0 Ω / pinu, zanim cokolwiek zostanie przecięte.

## 5. Twardy STOP (potwierdzony)

Nieznany poziom logiczny · konflikt wyjść · brak zapasu 3,3 V · backfeed USB/GPIO · reset PLC
podczas próby · niekontrolowane stany wyjść · brak drogi powrotu do oryginalnego portu.
Dodatkowo: **nie podłączać niczego do pinu `3V3` XIAO z zewnątrz** (D8).

## 6. Czego jeszcze brakuje

- Zdjęcia `IMG_0819…0823` nie zostały znalezione w `Downloads` ani `photo/` — **mapa punktów
  pomiarowych jest opisowa** (piny względem kropki pin 1). Oznaczenie na fotografii zrobić
  po dostarczeniu zdjęć (zapisać w `docs/modules/xiao-bridge/img/`).
- Odczyt nadruku układu, regulatora 3,3 V i pinoutu MINI-DIN — tylko z płytki/pomiaru.
