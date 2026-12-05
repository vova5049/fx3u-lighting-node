# fx3u-lighting-node

[English](README.md) · **Polski** <!-- tylko-md -->

Sterowanie oświetleniem domu na sterownikach **Mitsubishi FX3U**. W PLC jest mały węzeł
**XIAO ESP32-C6**, przylutowany do portu programującego (dziś PLC1 i PLC2). Węzeł łączy PLC z **MQTT** i **Home Assistant**,
łączy sterowniki między sobą przez **ESP-NOW** i wgrywa nowe programy PLC przez Wi-Fi.

![Architektura systemu](docs/instrukcja/img/architektura.svg)

## Najważniejsze cechy

- **Przycisk zawsze działa przez PLC.** Wi-Fi, serwer i HA dodają funkcje, ale lokalne światło od nich nie zależy.
  Gdy tabela jest uszkodzona, PLC pracuje 1:1 (przycisk = strefa).
- **Kliknięcia 1x, 2x, 3x i długie** dla każdego przycisku, rozpoznawane w PLC.
- **Tabela powiązań w PLC**, edytowana w panelu HA. Zmiana bez STOP, 1,8–1,9 s.
- **Powiązania między szafami** przez ESP-NOW — bez brokera i bez HA.
- **Wgranie programu PLC bez kabla i bez GX Works2:** podpisane wydanie, decyzja w HA, STOP, zapis,
  pełny odczyt, RUN; naprawa po przerwanym wgraniu.
- **Aktualizacja firmware przez Wi-Fi** z powrotem do starego obrazu.
- **Bezpieczeństwo:** MQTT przez TLS z własnym CA, konta i ACL, podpisy ECDSA P-256, HMAC dla ESP-NOW,
  TLS-PSK dla mostu serwisowego.
- **Złącze MINI-DIN działa dalej:** węzeł słucha linii z MINI-DIN i przekazuje ją do procesora, gdy GX Works2
  albo kabel SC-09 rozmawia z PLC (funkcja włączana w HA).

![Węzeł XIAO ESP32-C6 na płytce portu programującego FX3U](docs/instrukcja/img/foto-xiao-na-plytce-if.jpg)

## Dokumentacja

Instrukcja jest też w PDF: [instrukcja-fx3u-oswietlenie.pdf](docs/instrukcja/instrukcja-fx3u-oswietlenie.pdf).

| Rozdział | Treść |
|---|---|
| [1. Architektura systemu](docs/instrukcja/01-architektura.md) | Części, warstwy, przepływy danych, technologie |
| [2. Węzeł ESP32-C6 w PLC](docs/instrukcja/02-wezel-esp32c6.md) | Montaż, zdjęcia, tor sygnału, nasłuch i przekazywanie, firmware, konfiguracja |
| [3. Logika programu PLC](docs/instrukcja/03-logika-plc.md) | Wejścia X → M, klasyfikator, lampki wirtualne, strefy, wyjścia Y, praca 1:1 |
| [4. Tabela powiązań i synchronizacja](docs/instrukcja/04-tabela-i-siec-plc.md) | Zapis tabeli w locie, format wiersza, ESP-NOW, WLED |
| [5. MQTT i Home Assistant](docs/instrukcja/05-mqtt-i-home-assistant.md) | Broker, tematy, encje, pulpit, panel „Powiązania” |
| [6. Wgrywanie i aktualizacje](docs/instrukcja/06-wgrywanie-i-aktualizacje.md) | Program PLC, naprawa, OTA firmware, most serwisowy |
| [7. Bezpieczeństwo](docs/instrukcja/07-bezpieczenstwo.md) | Warstwy ochrony, certyfikaty, klucze, stan |
| [8. Słownik pojęć](docs/instrukcja/08-slownik.md) | Terminy |

## Struktura repozytorium

| Katalog | Zawartość |
|---|---|
| `stations/` | Konfiguracja stacji (wejścia, strefy, nazwy), programy wygenerowane (`out/`), rekordy wydań |
| `tools/` | Generator programu, wydania (`plc_release.py`, `fx_release.py`), OTA, tabela, CA, testy MQTT, pulpit HA |
| `firmware/fx3u-node/` | Firmware węzła (ESP-IDF 5.5): `main/` (zadania, MQTT), `components/fxcore/` (czysty C, testy hosta) |
| `ha/custom_components/fx3u_links/` | Komponent Home Assistant: panel „Powiązania”, karta PLC |
| `docs/` | Instrukcja, moduły, schematy, kwalifikacja instrukcji, mapy I/O |
| `tests/` | Testy Pythona (`pytest tests`) |

Kod toolchainu FX3U (kompilator, klient portu programującego, symulator) jest w osobnym repozytorium
`plc-workbench`. Tu jest przypięty pakiet z kontrolą SHA-256 (`artifacts/fx3u-toolkit/`).

## Polecenia

```bash
python3 tools/generate_all.py                     # programy stacji → stations/out/
pytest tests                                      # testy narzędzi
firmware/fx3u-node/scripts/host_test.sh           # testy rdzenia firmware na komputerze
firmware/fx3u-node/scripts/build.sh tx            # firmware węzła
python3 tools/build_instrukcja.py                 # PDF instrukcji
```

## Stan (2026-12-05)

Dwie stacje (PLC1, PLC2) pracują z tabelą powiązań. Oba węzły mają firmware z TLS. Port MQTT bez TLS
przyjmuje z LAN tylko WLED. Hasła MQTT zmienione po wdrożeniu TLS.
