> **Historia (stan 2026-12-05):** iteracje i rezystory z tego pliku nie zostały wykonane. Wykonane połączenie to 5 przewodów
> bez rezystorów i bramek (D1, D2, D3, GND, 3,3 V), z przecięciem ścieżki R → RX procesora. Schemat:
> `docs/schematy/eplan/fx3u-xiao-schemat.pdf`, opis: `docs/instrukcja/02-wezel-esp32c6.md`.

# Plan podłączenia XIAO ESP32-C6 do strony logicznej HVD32

Wszystkie wartości dotyczą stanu **po** PASS P0–P6 (`pomiary.md`). Przed tym — tylko pomiary.

## 1. Iteracja 1 — podsłuch RX-only (rekomendowana na start)

```
                 płytka FX 3U-1F                                  XIAO ESP32-C6
   procesor PLC                 SN65HVD32 (VP32)
   TX ───────────────┬────────► 3 D      Y 5 ─┐
                     │                    Z 6 ─┤── MINI-DIN ── SC-09 ── PC
   RX ◄──────────┬───┼──────────2 R      A 8 ─┤
                 │   │                    B 7 ─┘
                 │   │          1 VCC (3,3 V)
   GND ──────────┼───┼──────────4 GND ─────────────────────────── GND
                 │   │
                 │   └──[4,7 kΩ]*──────────────────────────────── D1 / GPIO1  (UART RX „PLC_TX”)
                 └──────[4,7 kΩ]───────────────────────────────── D2 / GPIO2  (UART RX „PLC_RX”)

   * jeśli P5 pokaże 5 V na D: 4,7 kΩ szeregowo + 6,8 kΩ do GND po stronie XIAO (≈2,96 V)
   D6 (GPIO16, TX0, logi ROM) i D7 — NIEPODŁĄCZONE.  Brak przewodu TX do PLC.
```

- Punkty lutowania: **nie na nóżkach SOIC**, tylko na padach/viach/rezystorach znalezionych
  w P3/P4, możliwie blisko HVD32. Rezystory 4,7 kΩ (0603/0805 albo THT) lutować **przy punkcie
  odczepu**, żeby wiszący przewód nie był anteną dołączoną bezpośrednio do sieci logicznej.
- Przewody: skrętka (sygnał + GND) ≤ 10 cm, odciążona mechanicznie (klej/opaska), bez
  przebiegu nad częścią zasilacza/wyjść tranzystorowych.
- Obciążenie toru: 4,7 kΩ do wejścia CMOS ≈ 0; przy zasilonym XIAO wejście ma ~nA **pod warunkiem
  wyłączenia domyślnego pull-upu RX** rdzenia Arduino (firmware robi to po `begin()`; sprawdzić P11).
  Przy wyłączonym XIAO prąd przez diodę ESD ≤ ~0,6 mA ze źródła zdolnego dać 8 mA
  (R) lub z wyjścia procesora (D) → nie zmienia poziomów (sprawdzić P5/P6 z XIAO OFF).
- **Wynik:** SC-09 działa bez zmian, XIAO widzi oba kierunki, nic nie może nadać.
- **Przed lutowaniem: osobne GO użytkownika**, po PASS P0–P6 i P11.

## 2. Iteracja 2 — możliwość nadawania (projekt, bez wykonania; wymaga osobnego GO)

Problem [DOK]: R HVD32 jest zawsze aktywnym wyjściem push-pull, więc TX z XIAO nie może
być podłączony równolegle. Rozdzielenie toru R → RX procesora jest konieczne.

Wariant **B-AND** (rekomendowany zamiast przełącznika/MUX):

```
  HVD32 R (pin 2) ──── X ────(rozdzielony tor: przecięcie lub zdjęty rezystor z P4)
                     │
                     ├──► A ┐
                            74LVC1G08 (AND, SOT-23-5, VCC = 3,3 V PLC) Y ──► RX procesora
  XIAO D3/GPIO21 ──► 74LVC1G07 (open-drain, VCC = 3V3 XIAO) ──┬──► B ┘
                                                              └─[10 kΩ]── 3,3 V PLC  (XIAO wyłączony ⇒ B=1)
  (odczep RX-only z iteracji 1 zostaje na R, przed bramką)
  zworka 0 Ω J1: R ──► RX procesora (montowana = oryginał, AND pominięty)
```

Dlaczego tak:
- UART spoczynkowo = 1, więc `RX = R AND XIAO_TX` przenosi zero z dowolnego źródła. Gdy
  XIAO milczy, wyjście = R (oryginał 1:1, plus ~4 ns opóźnienia bramki).
- XIAO bez zasilania: bufor 74LVC1G07 ma I_off (wyjście open-drain i wejście bez prądu przy VCC = 0),
  więc nie ściąga B; pull-up 10 kΩ trzyma B = 1. **Bez tego bufora** GPIO niezasilonego ESP32
  ściągałby B przez diodę ESD poniżej VIH, a RX procesora stałby w stanie break.
- Kryteria PASS (it. 2): XIAO bez zasilania → B ≥ 2,4 V i SC-09 działa; reset/boot XIAO
  zarejestrowany oscyloskopem na B: brak impulsów niskich (glitch = fałszywy bit start dla PLC).
- Brak nowego transceivera RS-422, jeden mały układ, rollback = zworka J1.
- Ryzyko: kolizja, gdy SC-09 i XIAO nadają jednocześnie → **firmware nadaje tylko po
  wykryciu ciszy na kanale `PLC_RX` ≥ 2 s** i nie podejmuje sesji podczas cudzej (już ma
  oba kanały do obserwacji). To reguła, nie gwarancja: klient PC może zacząć w trakcie transakcji
  XIAO. Ponadto driver HVD32 jest zawsze aktywny, więc **odpowiedzi PLC na zapytania XIAO trafiają
  też do PC jako niezamówione ramki**. Dlatego iteracja 2 obejmuje tylko
  odczyty (komenda `0` i ewentualnie `E0`; od 2026-12-02 także odczyt stanu CPU `F50100060` — kwalifikowany
  odczyt, decyzja D16), nigdy E1/STOP/RUN/FORCE bez kolejnej zgody, i ma test:
  GX/panel podłączony w trakcie odpytywania przez XIAO → brak błędów po stronie PC albo jawna procedura „jeden master”.

Wariant **A** (wylutowanie HVD32) — odrzucony jako cel. Traci MINI-DIN, a więc
i drogę serwisową GX/SC-09, co jest sprzeczne z wymaganiem możliwości powrotu.

## 3. Zasilanie XIAO — analiza

### 3.1. Co jest na XIAO ESP32-C6 (schemat v1.0, Seeed) [DOK]

- `VBUS` (USB-C, pad „5V”) i `VBAT` → ścieżka zasilania (tranzystor Q2 + dioda D3) → `+5V`
  → **SGM6029CYG/TR** (synchroniczny buck, L1 0,47 µH, wersja C: 1,8–3,3 V, 1 A) → `+3V3`
  → pad `3V3` („3V3_OUT, Power Output”).
- SGM6029 [DOK, datasheet SG Micro, XI 2022]:
  - VIN 1,95–5,5 V; **„100% Duty Cycle Operation Capability”**;
  - **Output Discharge:** po wyłączeniu (EN=0) podłącza **4 Ω** między wyjściem a GND
    (aktywne, jeśli VIN > UVLO i układ był wcześniej włączony);
  - abs. max: SW ≤ VIN + 0,3 V. Przy zewnętrznym napięciu na VOUT i niskim VIN dioda
    body tranzystora górnego (SW→VIN) przewodzi → **3,3 V cofa się na szynę +5V XIAO**
    (dalej do VBUS zatrzymuje ją D3; do ładowarki/VBAT — zależnie od Q2, nieudokumentowane).
- Ścieżka VBUS → +5V: tranzystor Q2 (LN237N3T5G) i **dioda Schottky'ego D3 (MBR…)** — spadek
  zależny od prądu, typowo 0,3–0,45 V przy setkach mA [DOK: schemat; wartość spadku do potwierdzenia].

### 3.2. Wariant „3,3 V PLC → pad 3V3 XIAO” — odrzucony [DEC]

1. **Backfeed:** szyna PLC zasila przez diodę body SGM6029 węzeł `+5V` XIAO (≈2,7 V),
   a stamtąd ładowarkę i węzeł VBUS. Producent tego nie opisuje i nie gwarantuje.
2. **Ryzyko zwarcia 4 Ω:** rozładowanie jest aktywne, gdy układ jest *wyłączony przez EN*
   przy VIN > UVLO (po wcześniejszym włączeniu). Przy szynie PLC na VOUT dioda body utrzymuje
   VIN ≈ 2,7 V > UVLO (1,95 V), więc każdy stan EN = 0 (np. zanik/odłączenie źródła sterującego EN)
   podłącza ~4 Ω do szyny 3,3 V PLC: ~0,8 A z zasilania procesora PLC. Na XIAO EN przetwornicy
   jest związany z jej wejściem (schemat), więc scenariusz jest mało prawdopodobny, ale nie
   wykluczony dokumentacją — wniosek opiera się głównie na punktach 1 i 3.
3. **Konflikt z USB-C:** podłączenie USB podczas zasilania z PLC = dwa źródła na jednej
   szynie 3,3 V (buck XIAO kontra regulator PLC).

### 3.3. Wariant „z 3,3 V PLC” przez pad 5V — [HIP], prawdopodobnie odrzucony

**Problem:** na ścieżce VBUS → +5V jest dioda Schottky'ego D3. Rachunek poniżej jej nie uwzględniał:
3,25 V − 0,1 V (idealna dioda) − ~0,35 V (D3) ≈ 2,8 V na VIN SGM6029 → `+3V3` < 3,0 V (min. ESP32-C6).
Jedyny sposób rozstrzygnięcia: **test na stole bez PLC** — zasilacz laboratoryjny 3,15 V na pad 5V,
firmware z Wi-Fi TX 8,5 dBm i pełną mocą, oscyloskop na 3V3, licznik resetów brown-out (konsola).
Jeśli 3V3 ≥ 3,0 V w szczytach i 0 resetów przez 30 min → wariant wraca do rozważenia; inaczej odrzucony.

Pierwotny opis (zostawiony do porównania):

```
  3,3 V PLC ──► idealna dioda (np. TI LM66100, ~0,1 V przy 350 mA*) ──► pad 5V/VBUS XIAO
                                                                     │
  USB-C (serwis) ───────────────────────────────── VBUS ─────────────┘
```

- SGM6029 przy VIN ≈ 3,2 V pracuje w 100% duty → `+3V3` ≈ VIN − I·R_DS(on)+L ≈ 3,1–3,2 V
  (ESP32-C6: 3,0–3,6 V [DOK]). **Ten rachunek pomija diodę D3 na XIAO — patrz wyżej; nieaktualny.**
- Idealna dioda blokuje cofanie 5 V z USB-C do szyny PLC (serwis bez rozłączania).
- XIAO wyłączony / USB odłączony: brak drogi z XIAO do szyny PLC poza prądem upływu diody.
- `*` wartość z karty LM66100 do potwierdzenia przy wyborze elementu (spadek zależy od R_ON i prądu).
- **Warunki dopuszczenia:** test na stole (wyżej) + P7 (zapas ≥ 500 mA zdolności źródła [DOK Espressif])
  + P8 (brak resetu PLC przy skokach obciążenia) = PASS + osobne GO. Do tego czasu **niedozwolony**.

### 3.4. Wariant domyślny do czasu pomiarów — osobne zasilanie [DEC]

- **Stół:** USB-C z laptopa (najprostsze, zgodne z Seeed).
- **W szafie:** jeśli PLC jest zasilany 24 V DC (wersja DSS — [HIP]): z tych samych zacisków
  24 V przez zabezpieczenie (bezpiecznik 0,5 A) i moduł buck 24→5 V (≥ 1 A), dalej
  **dioda Schottky'ego** → pad 5V XIAO. Nie obciążamy wewnętrznej elektroniki PLC.
- **Serwis USB-C:** pad 5V = VBUS złącza USB-C. Przy podłączonym zasilaczu zewnętrznym kabel USB
  dostałby 5 V wstecznie do portu laptopa. Procedura: najpierw odłączyć zasilanie zewnętrzne XIAO
  (zworka/złącze w linii 5 V), potem USB-C. Alternatywa: kabel USB z przerwanym VBUS (tylko dane).
- Masa: wspólna z GND logiczną płytki (wymagana przez odczepy). Jeżeli masa 24 V i masa
  logiczna nie są wspólne (sprawdzić P2), **dołącza się wyłącznie GND sygnałowy, a moduł
  zasilania musi być izolowany** — inaczej pętla mas.

### 3.5. Budżet prądowy (do uzupełnienia pomiarami)

| Odbiornik | Wartość | Status |
|---|---|---|
| HVD32 (bez obciążenia linii) | 3,8 mA typ, 6,4 mA max | [DOK] |
| HVD32 z obciążeniem magistrali (SC-09) | do zmierzenia | P8 |
| XIAO ESP32-C6, Wi-Fi TX (szczyty) | rzędu 300–360 mA (typowe wartości z kart ESP32-C6, nie zweryfikowane tutaj) | [HIP] — P10 |
| Wymóg Espressif dla źródła 3,3 V | ≥ 500 mA zdolności | [DOK] |
| Regulator 3,3 V PLC: I_max, inne odbiorniki | nieznane | P7 |

## 4. Gotowe do zamówienia (iteracja 1)

- 2× rezystor 4,7 kΩ (+ 2× 6,8 kΩ na wypadek dzielnika), przewód skrętka AWG30, koszulki.
- Pomiarowo: klips SOIC-8 (pomiar bez ryzyka zwarcia sąsiednich pinów), oscyloskop z dekoderem UART.
- Na iterację 2 (nie montować bez GO): 74LVC1G08 + 74LVC1G07 (SOT-23-5), rezystor 10 kΩ, zworka 0 Ω.
- Zasilanie w szafie: moduł buck 24→5 V ≥ 1 A, bezpiecznik 0,5 A, dioda Schottky'ego, złącze/zworka w linii 5 V.
