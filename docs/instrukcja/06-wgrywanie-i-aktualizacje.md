# Wgrywanie programu PLC i aktualizacja firmware

[English](../manual/06-writing-and-updates.md) · **Polski** <!-- tylko-md -->

Program PLC i firmware węzła zmieniasz bez kabla i bez GX Works2. Każde wydanie ma podpis. Instalację
wydania programu zaczyna człowiek w Home Assistant. Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Co można zmienić i jak](#1-co-można-zmienić-i-jak)
- [2. Wgranie programu PLC](#2-wgranie-programu-plc)
- [3. Naprawa po przerwanym wgraniu (recover)](#3-naprawa-po-przerwanym-wgraniu-recover)
- [4. Aktualizacja firmware węzła (OTA)](#4-aktualizacja-firmware-węzła-ota)
- [5. Most serwisowy (narzędzia PC przez Wi-Fi)](#5-most-serwisowy-narzędzia-pc-przez-wi-fi)
- [6. Zmiana programu w RUN (online change)](#6-zmiana-programu-w-run-online-change)
<!-- /SPIS -->

---

## 1. Co można zmienić i jak

| Zmiana | STOP PLC | Droga | Rozdział |
|---|---|---|---|
| Powiązania przycisków (tabela) | nie, ok. 1,9 s | Panel HA **Powiązania** → **Zapisz i wyślij** | [04-tabela-i-siec-plc.md](04-tabela-i-siec-plc.md) |
| Strefa ON/OFF, kliknięcie testowe | nie | Encja strefy w HA, `cmd/zone`, `cmd/vbit` | [05-mqtt-i-home-assistant.md](05-mqtt-i-home-assistant.md) |
| Zegar PLC | nie | Przycisk **Ustaw zegar PLC z NTP** albo automat | — |
| Program PLC | tak; czas zależy od liczby bloków i prędkości (1 blok: ok. 19 s od polecenia do RUN) | Podpisane wydanie → HA **Program PLC** → **Instaluj** | ten rozdział, §2 |
| Firmware węzła | nie (PLC pracuje) | Podpisany manifest → HA **Firmware węzła** → **Instaluj** | ten rozdział, §4 |

## 2. Wgranie programu PLC

![Wgranie programu PLC](img/wydanie-programu.svg)

**Przygotowanie (komputer serwisowy):**

1. Przygotuj źródło: CSV z generatora (`stations/out/PLCn.csv`). Projekt GX Works2 (`.gxw`)
   czyta tylko prywatna wtyczka `gxw_tool.py` (nie ma jej w publicznym repo).
2. Uruchom krok 1. Narzędzie kompiluje obraz, pokazuje różnice wobec programu, który węzeł zgłasza z PLC,
   i token:

   ```bash
   python3 tools/plc_release.py release ŹRÓDŁO --station plc1
   ```

3. Przeczytaj różnice. Gdy są poprawne, uruchom krok 2 z tokenem:

   ```bash
   python3 tools/plc_release.py release ŹRÓDŁO --station plc1 --approve TOKEN --publish
   ```

4. Narzędzie podpisuje wydanie kluczem prywatnym (ECDSA P-256), publikuje je jako retained
   `fx3u/<stacja>/program/release` i zapisuje rekord w `stations/releases/`. Zrób commit rekordu.

**Pierwsze wydanie (nowa instalacja):** bez wydania retained `plc_release.py` odmawia (nie ma bazy).
Pierwsze wydanie zrób ręcznie, jeden raz na stację:

1. Odczytaj obecny program przez most serwisowy (§5): `fx_cli.py backup … --out-dir backup-plc`.
   Plik `backup-plc/program.bin` ma całe okno programu (32 000 B).
2. Skompiluj nowy program i dopełnij go bajtami `0xFF` do tego samego rozmiaru:

   ```bash
   python3 tools/fx_cli.py compile-csv --experimental stations/out/PLC1.csv new.bin
   python3 -c "d = open('new.bin', 'rb').read()
   open('new-32k.bin', 'wb').write(d.ljust(32000, b'\xff'))"
   ```

3. Podpisz i opublikuj (`--seq 1`, baza = odczyt z punktu 1; `KONTO_PC.env` = plik konta narzędzi PC):

   ```bash
   python3 tools/fx_release.py make --station plc1 --layout observed_16k \
       --seq 1 --version v1 --out release.bin \
       --base backup-plc/program.bin --image new-32k.bin \
       --publish fx3u/plc1/program/release \
       --mqtt-env ~/.config/fx3u-node/KONTO_PC.env
   ```

Następne wydania: `plc_release.py` (wyżej).

**Kontrola w węźle (sama):**

- podpis zgodny z kluczem publicznym wkompilowanym w firmware;
- nazwa stacji, układ pamięci, numer `seq` większy niż ostatnio zainstalowany;
- obraz bazowy wydania = obraz odczytany teraz z PLC (SHA-256). Inny program w PLC = odmowa.

**Instalacja (Home Assistant):**

1. Otwórz encję **Program PLC**. Sprawdź dostępną wersję: 12 znaków hex (skrót SHA-256 obrazu) podane przez
   narzędzie w kroku 2. Tekst wersji wydania jest osobnym polem.
2. Kliknij **Instaluj**.
3. Węzeł zapisuje kopię obrazu bazowego i nowego obrazu we flash, sprawdza je i ustawia znacznik.
4. Węzeł zatrzymuje PLC (STOP) i sprawdza STOP odczytem.
5. Węzeł zapisuje tylko zmienione bloki. Każdy blok czyta z powrotem.
6. Węzeł czyta cały obraz i porównuje go bajt w bajt.
7. Węzeł uruchamia PLC (RUN), znowu czyta cały obraz i tryb CPU (dla układu 16k także sumę programu).
8. Węzeł zapisuje `seq`, potem kasuje znacznik i publikuje raport w HA. Gdy zapis `seq` się nie uda,
   znacznik zostaje.

Błąd w krokach 4–7: węzeł sam próbuje przywrócić stary obraz (zapis zmienionych bloków, odczyt, RUN).

> **Uwaga:** w czasie STOP wyjścia Y są wyłączone, światło nie działa. Po RUN włącz strefy, które
> świeciły przed wgraniem.

**Wycofanie:** zrób nowe wydanie ze starego źródła (poprzedni CSV albo `stations/releases/…/program.csv`).
Numer `seq` zawsze rośnie, więc stare wydanie nie wraca samo.

## 3. Naprawa po przerwanym wgraniu (recover)

Gdy węzeł straci zasilanie w krokach 4–6, PLC może mieć program mieszany i stać w STOP. Po restarcie
węzeł widzi znacznik i **nie robi nic sam**. W HA pojawia się **PLC wymaga naprawy**.

Kliknij **Napraw PLC (recover)**. Węzeł czyta PLC i porównuje z obiema kopiami we flash:

| Stan PLC | Działanie |
|---|---|
| Nowy obraz, RUN | Wgranie się udało. Zapis `seq`, znacznik skasowany. |
| Stary obraz, RUN | Stan końcowy = stary program (wgranie nie zaczęło zapisu albo stary obraz wrócił). Znacznik skasowany. |
| Nowy albo stary obraz, STOP | RUN, odczyt kontrolny, znacznik skasowany. |
| Obraz mieszany (tylko bloki z zapisu) | Sprawdzony STOP, zapis starego obrazu, odczyt, RUN. |
| Układ 16k: zła suma nowego obrazu / starego obrazu | Zapis starego obrazu / odmowa. |
| Zmiana poza blokami zapisu | Odmowa. Ktoś inny zmienił program. Znacznik zostaje. |

## 4. Aktualizacja firmware węzła (OTA)

**Komputer serwisowy:**

```bash
firmware/fx3u-node/scripts/build.sh tx
# bez --install: tylko publikacja; z --install: od razu cmd/fw
tools/fx_node_ota.sh plc1 build-tx
```

Skrypt kopiuje obraz na serwer HTTP w HA, podpisuje manifest (numer `seq`, rozmiar, SHA-256, adres obrazu)
i publikuje go jako retained `fx3u/<stacja>/firmware/release`.

**Home Assistant:** encja **Firmware węzła** → **Instaluj**.

**Węzeł:**

1. Sprawdza podpis manifestu, nazwę stacji, flagi obrazu i `seq` większy niż zapisany `fw_seq`.
2. Pobiera obraz do wolnego slotu (najwyżej 300 s), liczy SHA-256 w czasie pobierania, sprawdza rozmiar
   i nazwę projektu.
3. Zapisuje `fw_seq` (rollback go nie cofa: nowa próba wymaga wyższego `seq`), zmienia slot startowy, restart.
4. Nowy obraz jest **potwierdzony**, gdy: minęło ponad 120 s, zadanie PLC wykonało co najmniej 3 obiegi,
   minimum wolnej pamięci ≥ 16 384 B, piny OK i węzeł połączył się z MQTT.
5. Bez potwierdzenia przez 10 min (z dowolnej przyczyny) albo po restarcie przed potwierdzeniem
   bootloader wraca do starego obrazu.
6. Sprawdź wynik: identyfikator obrazu (`build=`) w wierszu **STAT** encji **Log węzła** oraz wpis
   „OTA image confirmed” w logu.

Węzły ze starym firmware nie przyjmują obrazu z zapisem programu (`WRITE_ENABLE`). Dla nich najpierw
obraz pośredni (`FX3U_TX_WRITE=n scripts/build.sh tx`), potem właściwy.

Obraz idzie przez HTTP. Integralność daje podpisany SHA-256, nie kanał.

## 5. Most serwisowy (narzędzia PC przez Wi-Fi)

Most daje narzędziom PC dostęp do portu programującego przez Wi-Fi (odczyt, kopia programu, diagnostyka).

1. W HA włącz **Tryb wgrywania przez Wi-Fi (10 min)**.
2. Na PC uruchom pośrednik TLS-PSK. Klucz bierze z pliku konfiguracji węzła:

   ```bash
   python3.13 tools/bridge_psk_proxy.py --node IP_WEZLA \
       --secrets firmware/fx3u-node/provision/secrets-plc1.env
   ```

3. Połącz narzędzie z `socket://127.0.0.1:5020`, np.:

   ```bash
   python3 tools/fx_cli.py backup --port socket://127.0.0.1:5020 \
       --wire-log backup-wire.jsonl --out-dir backup-plc
   ```

   Plik logu i katalog wyjściowy muszą być nowe.

Węzeł przyjmuje klientów tylko z tej samej podsieci, jednego naraz. Uzgodnienie TLS musi się zakończyć w 5 s.
Zły klucz rozłącza i wyłącza most. Sesję kończy też 120 s bezczynności. W czasie sesji węzeł wstrzymuje
własne odpytywanie PLC i przekazywanie MINI-DIN. Po 10 min most wyłącza się sam.

Stan prób: uwierzytelnienie TLS-PSK sprawdzone na płytce (zły klucz, zła tożsamość, dobra sesja). Pełna kopia
PLC2 przez most (program 32 000 B, wartości retencyjne): 95 s, PLC cały czas w RUN, program zgodny z git.

## 6. Zmiana programu w RUN (online change)

Toolkit ma polecenie `fx_cli.py online-change`: podmiana jednego bloku programu (do 64 B) bez STOP, z kontrolą
SHA-256 programu przed zmianą. To narzędzie serwisowe (kabel albo most). Węzeł nie używa go przy wydaniach: wydanie zawsze
robi STOP, pełny zapis i pełny odczyt.
