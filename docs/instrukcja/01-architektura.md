# Architektura systemu

[English](../manual/01-architecture.md) · **Polski** <!-- tylko-md -->

Sterowanie oświetleniem domu: sterowniki Mitsubishi FX3U, węzły ESP32-C6, MQTT i Home Assistant.
Stan: 2026-12-04. Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Cel i zasada główna](#1-cel-i-zasada-główna)
- [2. Architektura całości](#2-architektura-całości)
- [3. Warstwy systemu](#3-warstwy-systemu)
- [4. Przepływy danych w skrócie](#4-przepływy-danych-w-skrócie)
- [5. Technologie](#5-technologie)
- [6. Gdzie szukać szczegółów](#6-gdzie-szukać-szczegółów)
<!-- /SPIS -->

---

## 1. Cel i zasada główna

System steruje oświetleniem domu. W szafie są sterowniki PLC Mitsubishi FX3U-48M (dziś PLC1 i PLC2). Przyciski dzwonkowe są
podłączone do wejść **X**. Przekaźniki stref oświetlenia są podłączone do wyjść **Y**.

Zasada główna: **przycisk zawsze działa przez PLC.** Wi-Fi, serwer, Home Assistant i węzeł ESP32-C6 dodają
funkcje, ale lokalne światło nie zależy od nich. Gdy węzeł, sieć albo serwer nie działa, PLC w RUN dalej
steruje światłem według ostatniej tabeli. Nie działają wtedy tylko funkcje tej warstwy: powiązania między
PLC wymagają obu węzłów, powiązania z WLED wymagają HA i MQTT. Gdy tabela jest uszkodzona, PLC przechodzi na pracę awaryjną 1:1 (jeden przycisk =
jedna strefa).

## 2. Architektura całości

![Architektura systemu](img/architektura.svg)

| Część | Gdzie | Zadanie |
|---|---|---|
| **PLC FX3U-48M** | szafa, jeden na grupę pomieszczeń | Czyta przyciski, rozpoznaje typ kliknięcia, wykonuje tabelę powiązań, steruje lampami. |
| **Węzeł ESP32-C6** | wewnątrz PLC, na płytce portu programującego | Łączy PLC z Wi-Fi. Czyta stan PLC, zapisuje tabelę i żądania, wgrywa program, łączy się z innymi węzłami przez ESP-NOW. |
| **Broker MQTT** | Raspberry Pi (serwer domowy) | Przekazuje wiadomości między węzłami, Home Assistant, WLED i komputerem serwisowym. Wymaga TLS i logowania. |
| **Home Assistant** | ten sam Raspberry Pi | Pulpit „Oświetlenie”, panel „Powiązania”, aktualizacje programu PLC i firmware węzła. |
| **Komputer serwisowy** | dowolny PC w sieci | Przygotowuje i podpisuje wydania programu PLC i firmware. Ma klucze prywatne. |
| **WLED** | sterownik taśmy LED | Odbiera polecenia z HA przez MQTT. Jego przycisk może sterować strefą PLC. |

## 3. Warstwy systemu

Czytaj system od dołu do góry. Każda warstwa działa bez warstwy wyższej.

| Warstwa | Co robi | Co działa bez wyższej warstwy |
|---|---|---|
| 1. PLC | Przyciski, klasyfikator kliknięć, tabela powiązań, wyjścia | Całe sterowanie lokalne w obrębie jednego PLC |
| 2. Węzeł ESP32-C6 | Odczyt stanu, zapis tabeli i żądań, ESP-NOW | Powiązania między szafami (ESP-NOW nie wymaga brokera ani HA) |
| 3. MQTT | Transport wiadomości z TLS i kontrolą dostępu | — |
| 4. Home Assistant | Pulpit, edycja powiązań, aktualizacje | — |

## 4. Przepływy danych w skrócie

| Zdarzenie | Droga |
|---|---|
| Kliknięcie przycisku | X → PLC (klasyfikator, tabela) → Y. Węzeł czyta zmianę → MQTT → HA pokazuje stan. |
| Kliknięcie steruje lampą w innej szafie | PLC1 → węzeł 1 → ESP-NOW → węzeł 2 → żądanie w PLC2 → Y w PLC2. |
| Włączenie strefy w HA | HA → MQTT → węzeł → żądanie ON/OFF w PLC → Y. |
| Zmiana powiązania w HA | Panel „Powiązania” → podpisana tabela → MQTT → węzeł → zapis do PLC bez STOP. |
| Nowy program PLC | PC: różnice, podpis → MQTT → węzeł sprawdza → HA **Instaluj** → STOP, zapis, odczyt, RUN. |
| Nowy firmware węzła | PC: podpis → MQTT → HA **Instaluj** → węzeł pobiera obraz, sprawdza SHA-256, restart. |

## 5. Technologie

| Obszar | Technologia |
|---|---|
| PLC | Mitsubishi FX3U-48M (24 wejścia, 24 wyjścia), program drabinkowy z generatora w Pythonie albo z GX Works2 |
| Narzędzia PLC | Własny toolchain w Pythonie (kompilacja, odczyt, zapis, symulator). GX Works2 nie jest wymagany. |
| Węzeł | Seeed XIAO ESP32-C6, ESP-IDF 5.5, FreeRTOS, mbedTLS 3.6, rdzeń protokołu w czystym C (testy na komputerze) |
| Radio | Wi-Fi 2,4 GHz (MQTT), ESP-NOW (węzeł–węzeł) |
| Komunikacja | MQTT 3.1.1, broker Mosquitto 2.0, TLS (min. 1.2) z własnym urzędem certyfikacji (CA) |
| Interfejs | Home Assistant: MQTT Discovery, własny komponent `fx3u_links` (panel i karta), pulpit YAML z generatora |
| Podpisy | ECDSA P-256 (program PLC, firmware, tabela), HMAC-SHA256 (ESP-NOW), TLS-PSK (most serwisowy) |
| Dostęp zdalny | VPN (Headscale/Tailscale) do Home Assistant. Broker nie jest dostępny z internetu. |

## 6. Gdzie szukać szczegółów

| Temat | Rozdział |
|---|---|
| Węzeł, lutowanie, nasłuch i przekazywanie sygnału | [02-wezel-esp32c6.md](02-wezel-esp32c6.md) |
| Program PLC: wejścia, kliknięcia, strefy, wyjścia | [03-logika-plc.md](03-logika-plc.md) |
| Tabela powiązań i synchronizacja między PLC | [04-tabela-i-siec-plc.md](04-tabela-i-siec-plc.md) |
| Tematy MQTT i Home Assistant | [05-mqtt-i-home-assistant.md](05-mqtt-i-home-assistant.md) |
| Wgrywanie programu PLC i firmware węzła | [06-wgrywanie-i-aktualizacje.md](06-wgrywanie-i-aktualizacje.md) |
| Bezpieczeństwo, certyfikaty i klucze | [07-bezpieczenstwo.md](07-bezpieczenstwo.md) |
