# MQTT i Home Assistant

[English](../manual/05-mqtt-and-home-assistant.md) · **Polski** <!-- tylko-md -->

Ten rozdział opisuje drugą stronę komunikacji: broker MQTT, tematy węzła i to, co widać w Home Assistant.
Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Broker MQTT](#1-broker-mqtt)
- [2. Tematy węzła](#2-tematy-węzła)
- [3. Home Assistant: urządzenie „FX3U plc1”](#3-home-assistant-urządzenie-fx3u-plc1)
- [4. Pulpit „Oświetlenie”](#4-pulpit-oświetlenie)
- [5. Panel „Powiązania” (komponent fx3u_links)](#5-panel-powiązania-komponent-fx3u_links)
- [6. Sterowanie z innych programów](#6-sterowanie-z-innych-programów)
<!-- /SPIS -->

---

## 1. Broker MQTT

| Parametr | Wartość |
|---|---|
| Program | Mosquitto 2.0 na Raspberry Pi (serwer domowy) |
| Port dla węzłów i PC | 8883, TLS 1.2 lub 1.3, certyfikat serwera z własnego CA |
| Port 1883 (bez TLS) | 127.0.0.1: Home Assistant i narzędzie OTA na tym samym komputerze. Z LAN: tylko konto WLED (osobny plik haseł i ACL). |
| Logowanie | Obowiązkowe. Każdy węzeł ma osobne konto. |
| Uprawnienia (ACL) | Tabela niżej. |

**Konta i uprawnienia (stan 2026-12-04):**

| Konto | Czyta | Pisze |
|---|---|---|
| Home Assistant | wszystko | wszystko |
| Węzeł stacji | `fx3u/<swoja stacja>/#` | tylko tematy stanu swojej stacji (lista w §2 „Węzeł publikuje”, także `station/result`, `bridge/result`, `pins/result`) i `homeassistant/+/fx3u_<stacja>/#` |
| Narzędzia PC (wydania, tabela) | `fx3u/#` | `fx3u/+/program/release`, `fx3u/+/links/table` |
| OTA firmware | stan i log węzłów | `fx3u/+/firmware/release`, `fx3u/+/cmd/fw` |
| WLED | swój prefiks `wled/<id>/#` | swój prefiks |

Konto węzła nie może pisać poleceń `cmd/…` ani wydań. Przejęte hasło węzła nie daje więc sterowania światłem.

## 2. Tematy węzła

Prefiks tematów roboczych: `fx3u/<stacja>/`, np. `fx3u/plc1/state`. Discovery HA ma prefiks
`homeassistant/`.

**Węzeł publikuje:**

| Temat | Treść |
|---|---|
| `status` | `online` / `offline` (ostatnia wola, retained) |
| `state` | JSON: łącze, RUN, X i Y (bity jako liczba), czas skanu, błąd D8004, obcy nadawca, wydanie, prędkość portu |
| `zones/avail` | `online` tylko przy świeżym obrazie Y (encje stref są wtedy dostępne) |
| `vbits` | Lampki wirtualne własnej stacji (dla HA i WLED) |
| `diag` | Diagnostyka PLC: bateria, zaniki zasilania, skan min/maks, błędy D8061..D8068, zegar, odchyłka |
| `update/state`, `fw/state` | Encje aktualizacji: program PLC i firmware węzła |
| `links/result`, `links/state`, `links/neighbors` | Wynik zapisu tabeli, liczniki ESP-NOW, sąsiedzi |
| `deploy/state` | Stan mostu serwisowego (tryb wgrywania przez Wi-Fi) |
| `log` | Log węzła: wiersze **STAT** i **HEAP** co ok. 60 s, błędy, wyniki poleceń |

**Węzeł odbiera:**

| Temat | Kto | Treść |
|---|---|---|
| `cmd/zone/NN` | HA | `ON` / `OFF` strefy NN |
| `cmd/vbit/<typ>/<NN>` | HA | `TOGGLE`: kliknięcie testowe bez przycisku (typ 1..4, przycisk 00..23) |
| `cmd/install`, `cmd/recover` | HA | Wgraj wydanie programu / napraw PLC |
| `cmd/fw` | HA | Zainstaluj firmware węzła |
| `cmd/deploy` | HA | `ON`: most serwisowy na 10 min |
| `cmd/service`, `cmd/safe` | HA | Tryb serwisowy (węzeł nie rozmawia z PLC), wyjście z trybu bezpiecznego |
| `cmd/bridge`, `cmd/baud`, `cmd/clock`, `cmd/pins`, `cmd/station`, `cmd/layout` | HA | Przekazywanie MINI-DIN, prędkość portu, zegar, zamiana D1/D2, nazwa stacji, układ pamięci |
| `program/release` | PC (retained) | Podpisane wydanie programu PLC |
| `firmware/release` | PC (retained) | Podpisany manifest firmware |
| `links/table` | HA (retained) | Podpisana tabela powiązań |

Nie publikuj poleceń `cmd/…` jako retained. Węzeł ignoruje retained polecenie instalacji, naprawy, firmware,
zegara, nazwy, pinów i przekazywania. `cmd/baud` i `cmd/service` nie mają tej kontroli.

## 3. Home Assistant: urządzenie „FX3U plc1”

Każda stacja ma w HA urządzenie „FX3U <nazwa stacji>”. Węzeł zgłasza encje sam (MQTT Discovery). Nie musisz ich dodawać ręcznie.

| Grupa | Encje |
|---|---|
| Sterowanie | **Strefa NN (Yn)** — światło (`light`) dla każdej strefy, np. `light.fx3u_plc1_z19` = Y23 (NN dziesiętnie, Y ósemkowo) |
| Stan | **RUN**, **Łącze PLC**, **Czas skanu**, **Obcy nadawca**, **PLC wymaga naprawy**, X0..X27 |
| Aktualizacje | **Program PLC**, **Firmware węzła** (encje `update` z przyciskiem **Instaluj**) |
| Serwis | **Tryb serwisowy**, **Tryb wgrywania przez Wi-Fi (10 min)**, **Napraw PLC (recover)**, **Przekazywanie MINI-DIN (D2→D3)**, **Ustaw zegar PLC z NTP**, **Prędkość portu (żądana)** |
| Diagnostyka | Bateria PLC, zaniki zasilania, skan min/maks, błędy D8061..D8068, zegar PLC, **Sąsiedzi ESP-NOW**, **Log węzła** |

Logi na żywo: **Ustawienia → Urządzenia → MQTT → Konfiguruj → Nasłuchuj tematu** `fx3u/<stacja>/#`.

## 4. Pulpit „Oświetlenie”

Pulpit powstaje z generatora (`tools/ha_dashboard.py`) według nazw z konfiguracji stacji.

- **Przegląd:** karta każdego PLC (stan, łącze, tabela), „Teraz świeci”, strefy według pomieszczeń.
- Widoki stacji: strefy i przyciski jednego PLC.

Panel **Powiązania** to osobna pozycja w menu bocznym (niżej).

## 5. Panel „Powiązania” (komponent `fx3u_links`)

Komponent `fx3u_links` jest w Home Assistant (`custom_components/fx3u_links`). Ma panel w menu bocznym
i kartę `fx3u-plc-card`.

| Zakładka | Zadanie |
|---|---|
| **Mapa** | Przyciski i strefy wszystkich stacji |
| **Tabela** | Wszystkie wiersze powiązań |
| **Przyciski (PLC)** | Edycja wierszy: przycisk, typ kliknięcia, strefy, akcja, strefa odniesienia. **Zapisz i wyślij** wysyła tabelę do węzłów. |
| **WLED** | Powiązania PLC ↔ WLED. **Zapisz** zapisuje reguły w HA. |

Klucz podpisu tabeli (P-256) jest w katalogu konfiguracji HA. To inny klucz niż klucz wydań programu.
Węzeł przyjmuje tabelę podpisaną kluczem tabeli albo kluczem wydań.
Panel sprawdza wiersze przed zapisem: najwyżej 96 wierszy na stację, unikalna para (typ, przycisk),
maska niepusta, długie kliknięcie tylko **Włącz** albo **Wyłącz**.

## 6. Sterowanie z innych programów

Program zewnętrzny steruje strefą tak samo jak HA: `cmd/zone/NN` z `ON` albo `OFF`. Potrzebne jest konto
z prawem zapisu tego tematu w ACL. Dla nowego programu dodaj osobne konto
i wpis ACL tylko dla potrzebnych tematów.

Dane logowania trzymaj w pliku opcji (`~/.config/mosquitto_pub`, prawa 0600), nie w wierszu poleceń:

```bash
# ~/.config/mosquitto_pub: -h <broker> -p 8883 --cafile <ca.crt> -u <konto> -P <hasło>
mosquitto_pub -t fx3u/plc1/cmd/zone/04 -m ON
```
