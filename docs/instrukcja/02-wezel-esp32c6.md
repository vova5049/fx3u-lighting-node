# Węzeł ESP32-C6 w PLC

[English](../manual/02-node-esp32c6.md) · **Polski** <!-- tylko-md -->

Węzeł to płytka Seeed XIAO ESP32-C6. Jest wewnątrz sterownika FX3U, na płytce portu programującego.
Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Miejsce montażu](#1-miejsce-montażu)
- [2. Tor sygnału](#2-tor-sygnału)
- [3. Nasłuch i przekazywanie sygnału (MINI-DIN)](#3-nasłuch-i-przekazywanie-sygnału-mini-din)
- [4. Co węzeł robi z PLC](#4-co-węzeł-robi-z-plc)
- [5. Firmware węzła](#5-firmware-węzła)
- [6. Konfiguracja węzła (jeden raz, przez USB)](#6-konfiguracja-węzła-jeden-raz-przez-usb)
<!-- /SPIS -->

---

## 1. Miejsce montażu

Port programujący FX3U (złącze MINI-DIN) ma płytkę interfejsu **FX3U-IF**. Na niej jest układ RS-422
(IC1; opis na płytce: MAX3488ESA, pinout taki sam jak SN65HVD32). Węzeł jest przylutowany do strony logicznej tego układu (3,3 V). Złącze MINI-DIN
działa dalej: kabel SC-09 i GX Works2 można podłączyć jak dawniej.

![Węzeł XIAO ESP32-C6 na płytce FX3U-IF](img/foto-xiao-na-plytce-if.jpg)

Przewody skręcane w pary idą do nóżek IC1. Węzeł ma zasilanie 3,3 V z płytki PLC (pin 3V3 węzła).

> **Uwaga:** pin 3V3 węzła jest też wyjściem jego stabilizatora. Gdy podłączysz USB-C, oba źródła 3,3 V są połączone.
> Obserwacja: tak robiono krótko, przy pracującym PLC (PLC2 2026-12-02, PLC1 i PLC2 2026-12-05), bez usterki.
> Prąd między oboma stabilizatorami nie jest zmierzony, więc to ryzyko nie jest wykluczone.
> Praktyka właściciela: USB-C tylko na czas zapisu (wgranie, konfiguracja), potem od razu odłącz.
> Bezpieczniejszy wariant przy następnym otwarciu PLC: złącze albo zworka w przewodzie 3,3 V, rozłączana przed USB-C.

![Płytka FX3U-IF: przewody do IC1](img/foto-plytka-if-przewody.jpg)

![Płytka FX3U-IF od spodu: przewód zasilania](img/foto-plytka-if-spod.jpg)

Po montażu płytka wraca do PLC. Z zewnątrz PLC wygląda jak oryginał. Złącze USB-C węzła służy tylko do
pierwszego wgrania i do zapisu konfiguracji (hasła Wi-Fi, konto MQTT, klucz łącza).

![PLC FX3U-48M w szafie](img/foto-plc-szafa.jpg)

![Kabel USB-C do węzła (pierwsze wgranie)](img/foto-plc-usb.jpg)

## 2. Tor sygnału

![Tor sygnału portu programującego](img/tor-sygnalu.svg)

| Pin węzła | Funkcja | Połączenie |
|---|---|---|
| **D1** (GPIO1) | Odbiór odpowiedzi PLC | Linia TX procesora PLC (wejście D układu IC1). Tylko odczyt. |
| **D2** (GPIO2) | Nasłuch zapytań z MINI-DIN | Wyjście R układu IC1. Ta linia szła dawniej prosto do RX procesora. |
| **D3** (GPIO21) | Nadawanie do PLC | RX procesora PLC, za przeciętą ścieżką. |
| **GND** | Masa | Masa logiki PLC (GND układu IC1). |
| **3V3** | Zasilanie 3,3 V | Z płytki FX3U-IF (przewód od spodu płytki). |
| **D6** (GPIO16) | nie podłączony | Pamięć ROM nadaje na nim tekst przy starcie. |

Połączenie to 5 przewodów: D1, D2, D3, GND i 3,3 V. Nie ma rezystorów ani bramek.

Ścieżka między wyjściem R a RX procesora jest przecięta. D2 jest przylutowany przed cięciem (strona IC1), D3 za cięciem (strona procesora). Dlatego każdy bajt do procesora przechodzi przez
węzeł. Odpowiedzi PLC idą bez zmian do MINI-DIN i równolegle do D1.

## 3. Nasłuch i przekazywanie sygnału (MINI-DIN)

Węzeł słucha linii D2. To dawna linia „TX z MINI-DIN do procesora”. Gdy na niej jest ruch, inny nadawca
(GX Works2, kabel SC-09) rozmawia z PLC. Gdy przekazywanie jest włączone, węzeł:

1. Przekazuje bajty z D2 na D3 bez zmian, z tą samą prędkością. W chwili zmiany prędkości bajt może
   zginąć; GX wtedy powtarza ramkę. Sprawdzono z GX na PLC2: diagnostyka, 115 200 b/s.
2. Wstrzymuje własne zapytania. Obcy nadawca ma pierwszeństwo.
3. Wraca do własnych zapytań po 2 s ciszy (po przejściu GX na 115 200 b/s: po 60 s).
4. Przełącza swoje UART-y na 115 200 b/s, gdy GX negocjuje tę prędkość, i z powrotem na 9600 b/s.

Przekazywanie włącza przełącznik HA **Przekazywanie MINI-DIN (D2→D3)**. Stan zostaje w pamięci węzła po
restarcie.

> **Uwaga:** gdy węzeł jest wyłączony, w resecie albo zapisuje własną pamięć flash, złącze MINI-DIN nie
> działa. Przyczyna: przecięta ścieżka. Aby wrócić do oryginału, połącz przeciętą ścieżkę i odlutuj przewód D3.

## 4. Co węzeł robi z PLC

| Zadanie | Jak często | Zapis do PLC |
|---|---|---|
| Odczyt okna statusu D24..D41 (lampki wirtualne, Y, epoka, sygnatura) | przerwa 100 ms między obiegami (10 ms w czasie zapisu tabeli) | nie |
| Żądania ON/OFF stref z HA i z innych PLC (D36..D39), kliknięcia testowe (D88..D95) | gdy jest żądanie | tak, tylko te okna |
| Kopia stanu innych PLC (D48 + 8·s) | po zmianie | tak, tylko okno kopii |
| Tabela powiązań (D400..D591, zatwierdzenie D592..D594) | po zmianie, kontrola co 10 min | tak, bez STOP |
| Zegar PLC z NTP (skrzynka D80..D87) | odchyłka > 2 s, najwyżej co 6 h | tak, tylko skrzynka |
| Diagnostyka: D8000..D8012, zegar D8013..D8019, błędy D8060..D8069 | okresowo (zegar co 10 s) | nie |
| Wgranie programu (STOP, zapis, RUN) | tylko po **Instaluj** w HA | tak |

Węzeł nie steruje wyjściami Y bezpośrednio i nie używa FORCE. Własne zapisy węzła przechodzą przez filtr
adresów: tylko okna z tabeli wyżej. Wyjątki: wgranie programu po **Instaluj** oraz bajty przekazywane
z MINI-DIN i z mostu serwisowego (to sesje innego programu, np. GX; filtr ich nie sprawdza).

## 5. Firmware węzła

| Element | Opis |
|---|---|
| Platforma | ESP-IDF 5.5, FreeRTOS, jeden rdzeń RISC-V 160 MHz, 512 KB SRAM, 4 MB flash |
| Rdzeń `fxcore` | Czysty C bez ESP-IDF: protokół portu programującego, wgrywanie i odzyskiwanie, wydania, tabela, ESP-NOW. Testy na komputerze. |
| Partycje | Dwa sloty firmware (`ota_0`, `ota_1`) z powrotem do starego obrazu. `fxcfg`: konfiguracja i sekrety. `fximg`: kopie obrazów programu PLC na czas wgrywania. |
| Wersje | Build `tx`: nadawanie, zapis programu, 115 200 b/s, zegar, ESP-NOW. Zapis programu jest włączony w czasie kompilacji (`WRITE_ENABLE`). Bez tej opcji węzeł nie ma ramek zapisu programu; zostają tylko zapisy słów D z okien (zegar, żądania), gdy włączono te funkcje. |
| Zdrowie | Śledzenie wolnej pamięci (wiersz **HEAP** w logu z fazą minimum), stos zadań, liczniki błędów. Tryb bezpieczny po kilku szybkich restartach. |

## 6. Konfiguracja węzła (jeden raz, przez USB)

Konfiguracja jest w partycji `fxcfg`. Nie ma jej w obrazie firmware. Zapis przez USB jest potrzebny tylko:

- przy pierwszym uruchomieniu;
- po zmianie hasła Wi-Fi, hasła MQTT albo klucza łącza.

Zwykłe aktualizacje firmware idą przez Wi-Fi (rozdział [06-wgrywanie-i-aktualizacje.md](06-wgrywanie-i-aktualizacje.md)).

| Klucz | Znaczenie |
|---|---|
| `wifi_ssid`, `wifi_pass` (+ 2 zapasowe sieci) | Sieci Wi-Fi. Następna sieć po 3 błędach poprzedniej. |
| `mqtt_uri`, `mqtt_user`, `mqtt_pass` | Broker i konto węzła. Stary adres brokera domowego `mqtt://<broker>:1883` (wpisany w firmware) firmware zmienia sam na `mqtts://<broker>:8883`. Inny adres `mqtt://` firmware odrzuca. |
| `station` | Nazwa stacji, np. `plc1`. Prefiks tematów `fx3u/<stacja>/`. |
| `link_key` | Wspólny klucz 32 B: podpis ramek ESP-NOW i klucz mostu serwisowego. |
| `layout`, `x_count`, `y_count` | Układ pamięci programu, liczba wejść i wyjść w HA. |
| `ntp`, `tz`, `clk_d`, `clk_auto` | Czas z NTP, strefa czasowa, skrzynka zegara PLC. |
