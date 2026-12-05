# Mapa punktów pomiarowych i checklista (PASS/FAIL)

> **Stan wykonania (2026-12-05):** węzeł jest połączony 5 przewodami bez rezystorów i bramek: D1 (sieć D), D2 (sieć R
> przed cięciem), D3 (RX procesora za cięciem), GND, 3,3 V z płytki PLC. Analiza poniżej (rezystory, bramka AND,
> osobne 5 V) jest historią decyzji. Aktualny schemat: `docs/schematy/eplan/fx3u-xiao-schemat.pdf`.


**Masy i przyrządy (przed czymkolwiek):** masa sondy oscyloskopu jest połączona z PE. Laptop na
USB-C i PC z SC-09 to kolejne masy, a przewód GND odczepu jest cienki (AWG30). Dlatego:
(1) multimetrem zmierzyć napięcie AC i DC między GND logiki płytki (po P2) a PE; ma być < 1 V,
inaczej STOP i analiza; (2) klips masy oscyloskopu tylko do zweryfikowanego GND (P2), nigdy do
innych punktów; (3) pierwsze próby z XIAO z laptopem **na baterii** (bez zasilacza), a SC-09 z innego
komputera tylko po (1).

Zasady: PLC **odłączony od maszyny/obwodów oświetlenia** (stanowisko), zasilanie PLC
właściwe dla wersji (FX3U-48MT/**DSS** = 24 V DC — [HIP] z oznaczenia na zdjęciu;
potwierdzić tabliczką). Sondy z cienkimi grotami / klipsy SOIC; między nóżkami SOIC-8
raster 1,27 mm — **nie mierzyć „z ręki” dwóch sąsiednich pinów naraz**. Każdy wynik
zapisać w `docs/evidence/xiao-bridge/YYYYMMDD-<punkt>.md` (wartość, przyrząd, zdjęcie).

## Punkty

Numeracja pinów SOIC-8 HVD32: pin 1 przy kropce/ścięciu, dalej przeciwnie do ruchu
wskazówek zegara patrząc z góry (1–4 jeden bok, 5–8 drugi; pin 8 naprzeciw pinu 1). [DOK]

| ID | Gdzie | Sygnał | Typ pomiaru | Stan PLC |
|---|---|---|---|---|
| P0 | obudowa SOIC-8 przy MINI-DIN | nadruk (VP32?), kropka pin 1 | lupa / zdjęcie makro | OFF |
| P1 | HVD32 pin 1 ↔ pin 4 | VCC–GND | V DC | ON |
| P2 | HVD32 pin 4 ↔ masa złącza MINI-DIN, ↔ minus zasilania PLC | GND logiczna | ciągłość (Ω) | OFF |
| P3 | HVD32 pin 3 (D) → najbliższy element (rezystor/via) → kierunek procesora | tor TX PLC | ciągłość, opis elementów pośrednich | OFF |
| P4 | HVD32 pin 2 (R) → najbliższy element → kierunek procesora | tor RX PLC | ciągłość, opis; **szukać rezystora szeregowego** (kandydat na punkt rozdziału, iteracja 2) | OFF |
| P5 | HVD32 pin 3 (D) | TX PLC, TTL | oscyloskop: poziom spoczynkowy, VOH/VOL, polaryzacja (idle-high?), prędkość | ON + aktywny klient SC-09 |
| P6 | HVD32 pin 2 (R) | RX PLC, TTL | jw. + **bez SC-09**: oczekiwane idle-high (failsafe [DOK]) | ON, z SC-09 i bez |
| P7 | źródło VCC HVD32 → regulator 3,3 V | tor zasilania 3,3 V | ciągłość OFF, identyfikacja układu (nadruk → datasheet → I_max) | OFF |
| P8 | szyna 3,3 V pod obciążeniem | zapas prądu | obciążenie elektroniczne/rezystor skokowo, oscyloskop AC na szynie | ON (stanowisko) |
| P9 | MINI-DIN wszystkie piny ↔ GND | identyfikacja pinoutu i ewentualnego zasilania portu | V DC względem GND, ciągłość do Y/Z/A/B HVD32 | ON / OFF |
| P10 | XIAO osobno | prąd XIAO | boot, Wi-Fi connect, ciągłe HTTP; amperomierz z rejestracją szczytów lub shunt + oscyloskop | — |
| P11 | odczepy podłączone, **PLC ON / XIAO OFF** | zasilanie pasożytnicze i obciążenie toru | V na pinie 3V3 XIAO; poziomy D/R (P5/P6) z XIAO wyłączonym | ON |
| P12 | odczepy podłączone, **PLC OFF / XIAO ON** | wsteczne zasilanie PLC przez odczepy | V na D, R i VCC HVD32 (pin 1) | XIAO ON |

Kolejność: P0 → P2 → (masy) → P3 → P4 → P7 (wszystko OFF) → P1 → P6 → P5 → P9 (ON) → P10 →
**GO na lutowanie odczepów** → P11 → P12 → pierwsza próba funkcjonalna. P8 (obciążenie szyny PLC) — tylko z osobnym GO.

## Kryteria PASS/FAIL

| ID | PASS | FAIL → akcja |
|---|---|---|
| P0 | Nadruk czytelny i zgodny z HVD32 (VP32) lub MAX3488; pin 1 jednoznaczny | nieczytelny / inny układ → STOP, nowy datasheet, nowa mapa |
| P1 | 3,0–3,6 V | poza zakresem → STOP: założenia o 3,3 V nieprawdziwe |
| P2 | < 1 Ω do masy MINI-DIN i minusa zasilania | izolowana masa portu → STOP, analiza (port izolowany?) |
| P3 | Tor zidentyfikowany do procesora lub do elementu pośredniego; zapisane elementy | tor przez nieznany bufor → dopisać element, pomiar po obu stronach |
| P4 | jw.; zapisane, czy jest rezystor szeregowy (wartość) | brak dostępnego punktu → iteracja 2 wymaga podniesienia nóżki (osobne GO) |
| P5 | Idle = wysoki, VOH ∈ [2,4; 3,6] V, VOL < 0,4 V, ramki 7E1 9600 (i 115200 przy GX) czytelne dekoderem UART oscyloskopu | VOH > 3,6 V (np. 5 V) → dzielnik 4,7k/6,8k (README D4); inna polaryzacja → zmiana `invert` w firmware |
| P6 | Idle = wysoki bez SC-09; ramki ENQ/STX widoczne podczas sesji | stan niski bez SC-09 → STOP (tor inny niż założony) |
| P7 | Regulator zidentyfikowany, I_max i inne odbiorniki znane, zapas ≥ **500 mA** zdolności (wymóg Espressif dla źródła 3,3 V [DOK]) | brak danych/zapas < 500 mA → zasilanie XIAO osobne (README D7), koniec tematu 3,3 V |
| P8 | **Osobne GO.** Przy skokach obciążenia 0 → P10 (zmierzony szczyt XIAO) szyna nie spada poniżej progu wynikającego z testu na stole (`podlaczenie.md` §3.3), PLC bez resetu i bez błędu (`diagnostics` read-only po próbie). Wartości progów: [DEC] po P10 i teście na stole | spadek/reset/błąd → zasilanie osobne |
| P9 | Pinout zgodny z HVD32 (A/B/Y/Z) + zidentyfikowane GND (+ ewentualne zasilanie) | niejasności → nie używać pinów MINI-DIN do zasilania |
| P10 | Zarejestrowany prąd średni i szczytowy XIAO w trybie firmware'u sniffera | — (to wartość wejściowa do P7/P8) |
| P11 | 3V3 XIAO < 0,5 V (brak istotnego zasilania pasożytniczego); poziomy D/R jak w P5/P6 | 3V3 XIAO podnosi się / poziomy zmienione → zwiększyć rezystory odczepu albo dodać bufor z I_off; STOP do decyzji |
| P12 | D, R, VCC HVD32 < 0,3 V | wyższe → XIAO zasila PLC przez odczepy: STOP, sprawdzić pull-upy (firmware je wyłącza) i rezystory |

## Pierwsza próba funkcjonalna (po P0–P6 PASS)

Wymaga: P0–P6, P11, P12 = PASS i GO użytkownika na lutowanie. Sniffer na **własnym zasilaniu**
(USB-C z laptopa na baterii), przewody: D-tap → 4,7 kΩ → D1,
R-tap → 4,7 kΩ → D2, GND ↔ GND. PLC na stanowisku. Klient: `python -m fx3u status`
albo dawny panel web (poza repo) przez SC-09 (sesje tylko do odczytu).

PASS iteracji 1 (uszczegółowiony):

- `GET /api/status` pokazuje oba kanały z `frames_ok > 0`, `bad_frames == 0`, `gap_frames == 0`,
  `uart_errors == 0` i `pairing.paired` ≥ 100 przy `unpaired_responses == 0`;
- `GET /api/devices` zwraca dla odczytu X/Y/D te same wartości, co klient po stronie PC
  (porównanie skryptem albo ręcznie dla 3 próbek);
- w tym czasie: brak resetu PLC, `diagnostics` bez nowych błędów, klient PC bez nowych
  timeoutów w porównaniu z próbą bez XIAO (czyli podsłuch nie psuje sesji);
- odłączenie zasilania XIAO w trakcie sesji nie przerywa komunikacji SC-09.
