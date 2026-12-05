# xiao-sniffer — pasywny podsłuch portu programującego FX3U (XIAO ESP32-C6)

Iteracja 1 modułu [`docs/modules/xiao-bridge`](../../docs/modules/xiao-bridge/README.md).
**RX-only:** w iteracji 1 przewód TX do PLC fizycznie nie istnieje, a firmware (`static_assert(FX_ENABLE_TX == 0)`):
- nie przypisuje TX na UART1;
- na UART0 rdzeń 3.3.12 sam podpina U0TXD do GPIO16/D6 (`main.cpp` → `Serial0.setPins` przed `setup()`),
  więc firmware po `begin()` resetuje GPIO16 do wejścia;
- przed startem Wi-Fi czyta rejestr `GPIO_ENABLE_REG` i **zatrzymuje się** (`[HALT]`), jeśli GPIO1, GPIO2
  lub GPIO16 ma włączony driver wyjścia;
- wyłącza domyślny pull-up RX na GPIO1/2 (odczep ma być wysokoimpedancyjny).

| Pin XIAO | Sieć na płytce FX 3U-1F | Kanał | Co widać |
|---|---|---|---|
| D1 / GPIO1 | HVD32 pin 3 (D) przez 4,7 kΩ | `plc_tx` | odpowiedzi PLC |
| D2 / GPIO2 | HVD32 pin 2 (R) przez 4,7 kΩ | `plc_rx` | żądania klienta SC-09 |
| GND | HVD32 pin 4 | — | — |
| D6/D7 | **niepodłączone** (log ROM UART0) | — | — |

PLC odpowiada tylko na zapytania. Ramki pojawiają się więc wyłącznie podczas aktywnej sesji
po SC-09 (GX, dawny panel web (poza repo), `python -m fx3u status/watch`).

## API (tylko GET, LAN)

- `GET /` — prosty podgląd (odświeżanie co 2 s).
- `GET /api/status` — build ID, baud (auto 9600…115200, 7E1), RSSI, liczniki per kanał
  (`frames_ok`, `bad_frames`, `noise`, `enq/ack/nak`, `uart_errors`), parowanie.
- `GET /api/frames?since=N` — ostatnie 128 tokenów (ramki skrócone do 48 znaków).
- `GET /api/devices` — wyniki sparowanych odczytów komendy `0` (adres, hex, nazwa pierwszego
  punktu: X/Y ósemkowo; słowa D/TN/CN jako int16 LE).
- `tcp://<host>:2323` — tylko przy `FX_ENABLE_TCP=1`: tekstowy strumień, 1 klient, wejście ignorowane,
  nieblokujący (`tcp_dropped` w statusie).

Bezpieczeństwo sieci (świadomie, D9): brak uwierzytelnienia, ogłaszanie mDNS, hasło Wi-Fi jawnie we flashu.
Dane są tylko do odczytu; używać w zaufanym LAN/VLAN, nie wystawiać do Internetu.

## Warstwy testów i dowody

| Warstwa | Polecenie | Stan 2026-11-07 |
|---|---|---|
| host | `scripts/host_test.sh` (g++, ASan/UBSan, ASLR off, timeout 60 s) | **PASS 43/43**, w tym 4 ramki z próby sprzętowej |
| target build | `FX_DEPS=~/code/l47-track/tools/l47-supla-gateway/.deps scripts/build.sh build` | **kompiluje** bez ostrzeżeń, 1 067 830 B (81%), RAM 18% |
| target boot | wgrać przez USB-C, konsola: `[boot] GPIO_ENABLE=…` bez `[HALT]`; oscyloskop na D6/D1/D2 podczas resetu: brak aktywnego sterowania | nie wykonano |
| bench | `tools/bench_replay.py` przy 9600 **i 115200**, równolegle odpytywanie `/api/frames` co 100 ms: `bad_frames == 0`, `gap_frames == 0`, wszystkie wartości zgodne | nie wykonano |
| field | podłączenie w PLC wg `pomiary.md` (po P0–P6 PASS i zgodzie) | **zablokowane do GO** |

## Budowanie i wgranie (wgranie tylko na stole, z USB-C)

```bash
cp xiao_sniffer/secrets.example.h xiao_sniffer/secrets.h   # SSID/hasło, plik git-ignored
scripts/build.sh setup        # albo FX_DEPS=<istniejące .deps z tymi samymi wersjami>
scripts/build.sh build        # build/fw/xiao_sniffer.ino.bin + SHA256SUMS
```

Wgranie z Windows (WSL nie widzi COM bez usbipd, patrz dokumentacja `usbipd`). Przed wgraniem:
`esptool --port COMn read-mac` i porównanie MAC z zapisanym przy pierwszym wgraniu.

Odczyt UART działa w osobnym zadaniu FreeRTOS (priorytet 3, co 1 ms), więc HTTP nie zaburza
pomiaru przerw między bajtami. `bad_frames` liczy tylko błędy treści; przerwane ramki (`gap_frames`)
nie wpływają na auto-baud. Auto-baud przełącza się wyłącznie, gdy w oknie 1,5 s nie ma żadnej ramki
z poprawną sumą, a są błędy (śmieci, błędy parzystości/ramki UART).

Opcje kompilacji (`--build-property compiler.cpp.extra_flags=...`): `FX_FIXED_BAUD=9600`, `FX_ENABLE_TCP=1`,
`FX_RX_INVERT=1` (tylko jeśli P5/P6 pokażą logikę idle-low), `FX_WIFI_TX_POWER` (domyślnie 8,5 dBm,
co obniża szczyty prądu).

## Rollback

Firmware: wgrać poprzedni obraz albo dowolny inny; XIAO nie ma wpływu na PLC.
Sprzęt: `docs/modules/xiao-bridge/README.md` §4.
