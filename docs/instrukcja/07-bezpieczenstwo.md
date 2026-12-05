# Bezpieczeństwo, certyfikaty i klucze

[English](../manual/07-security.md) · **Polski** <!-- tylko-md -->

Zasada: światło musi działać, a obca osoba w sieci Wi-Fi nie może zmienić programu PLC ani sterować
światłem. Każda warstwa ma osobną ochronę. Terminy: [08-slownik.md](08-slownik.md).

## Spis treści

<!-- SPIS -->
- [1. Warstwy ochrony](#1-warstwy-ochrony)
- [2. Certyfikaty TLS: gdzie są](#2-certyfikaty-tls-gdzie-są)
- [3. Klucze podpisu i sekrety: gdzie są](#3-klucze-podpisu-i-sekrety-gdzie-są)
- [4. Most serwisowy TLS-PSK](#4-most-serwisowy-tls-psk)
- [5. Stan i zadania otwarte (2026-12-05)](#5-stan-i-zadania-otwarte-2026-12-05)
<!-- /SPIS -->

---

## 1. Warstwy ochrony

| Zagrożenie | Ochrona |
|---|---|
| Podsłuch haseł i poleceń w Wi-Fi | MQTT przez TLS 1.2+ (port 8883). Węzeł sprawdza certyfikat brokera własnym CA. Port 1883 bez TLS z LAN przyjmuje tylko WLED. |
| Obcy klient MQTT | Logowanie obowiązkowe, osobne konto na węzeł, ACL: węzeł czyta tylko swój prefiks i pisze tylko tematy stanu (rozdział [05-mqtt-i-home-assistant.md](05-mqtt-i-home-assistant.md)). |
| Fałszywy program PLC | Podpis ECDSA P-256. Klucz publiczny jest w firmware. Kontrola stacji, `seq` i obrazu bazowego. |
| Fałszywy firmware | Podpisany manifest (rozmiar, SHA-256, `seq`). Powrót do starego obrazu bez potwierdzenia. |
| Fałszywa tabela powiązań | Podpis ECDSA P-256 (klucz tabeli z HA albo klucz wydań). Tylko wyższa wersja. |
| Fałszywe ramki ESP-NOW | HMAC-SHA256 z kluczem `link_key`, numer ramki, reguła wieku 3 s. |
| Dostęp do portu PLC przez sieć | Most tylko po włączeniu w HA, 10 min, TLS-PSK (klucz z `link_key` i nazwy stacji). |
| Błąd węzła w czasie wgrywania | Kopie obrazów we flash, znacznik, **Napraw PLC (recover)**. |
| Przypadkowy zapis do PLC | Zapis programu włączony tylko w buildzie z `WRITE_ENABLE`. Filtr adresów: własne zapisy węzła tylko do okien D. MINI-DIN i most przekazują bajty bez filtra (most tylko po włączeniu w HA). |
| Utrata sieci albo serwera | PLC steruje światłem sam; tabela uszkodzona → praca 1:1. |
| Dostęp z internetu | HA tylko przez VPN; w VPN SSH i MQTT 1883 są zablokowane (sprawdzone). Projekt nie otwiera portów w routerze. Testu z internetu jeszcze nie było. |

## 2. Certyfikaty TLS: gdzie są

| Plik | Miejsce | Uwagi |
|---|---|---|
| Klucz prywatny CA | komputer serwisowy, `~/.config/fx3u-node/ca/` (prawa 0600) | Tylko tam. Nie kopiuj na serwer ani do repozytorium. |
| Certyfikat CA (`ca.crt`) | komputer serwisowy, broker (`/etc/mosquitto/certs/`), firmware (`firmware/fx3u-node/keys/mqtt_ca.crt`, wkompilowany) | Ważny 20 lat. Publiczny. |
| Certyfikat serwera (`server.crt`) | broker, `/etc/mosquitto/certs/` | Ważny 5 lat. Nazwy: adres IP brokera i nazwa hosta. |
| Klucz serwera (`server.key`) | broker, `/etc/mosquitto/certs/` (0600, właściciel `mosquitto`) | — |

Narzędzie `tools/mqtt_tls_ca.py` tworzy CA (`init`) i certyfikat serwera (`server`).

**Wymiana certyfikatu serwera:**

1. Zrób nową parę `server.crt` i `server.key` z tym samym CA (`tools/mqtt_tls_ca.py server`).
2. Skopiuj oba pliki na broker do `/etc/mosquitto/certs/`. Klucz: prawa 0600, właściciel `mosquitto`.
3. Uruchom ponownie Mosquitto.

Węzłów nie zmieniasz (ufają CA). Rób to przy działającym internecie: węzeł sprawdza ważność
certyfikatu według czasu z NTP. Bez NTP węzeł używa daty kompilacji firmware jako dolnej granicy czasu.

**Wymiana CA:** wymaga nowego firmware we wszystkich węzłach i obrazu przejściowego, który ufa obu CA.
Kolejność: OTA z obu CA → nowy certyfikat brokera z nowego CA → OTA tylko z nowym CA. Obraz ufający
tylko nowemu CA przy starym certyfikacie brokera nie połączy się z MQTT i wróci do starego obrazu.

## 3. Klucze podpisu i sekrety: gdzie są

| Klucz / sekret | Miejsce | Do czego |
|---|---|---|
| Klucz prywatny wydań | komputer serwisowy, `~/.config/fx3u-node/release-key.pem` (0600) | Podpis programu PLC i firmware |
| Klucz publiczny wydań | `firmware/fx3u-node/keys/release_pub.bin`, wkompilowany | Kontrola w węźle. Nowy klucz = nowy firmware. |
| Klucz tabeli powiązań | katalog konfiguracji HA, `fx3u_links_key.pem` (0600) | Podpis tabeli przez HA |
| `link_key` (32 B) | partycja `fxcfg` węzła; na PC `firmware/fx3u-node/provision/secrets*.env` (0600, poza git) | ESP-NOW (HMAC), most (TLS-PSK) |
| Hasła Wi-Fi, konto MQTT węzła | partycja `fxcfg` węzła; na PC pliki `secrets*.env` (0600, poza git) | Logowanie węzła |
| Hasła MQTT narzędzi PC | `~/.config/fx3u-node/*.env` (0600) | Narzędzia wydań i testów |

Zasady:

- Sekrety nie są w obrazie firmware (są w partycji `fxcfg`). Skrypt budowy szuka w obrazie haseł Wi-Fi,
  konta MQTT i `link_key` z `provision/secrets.env` (gdy plik istnieje) i odmawia obrazu z taką wartością.
- Sekrety nigdy nie są w argumentach poleceń (widać je na liście procesów). Narzędzia czytają je z plików 0600.
- Firmware nie wypisuje sekretów w logu (tylko `set` / `unset`).
- Zmiana hasła Wi-Fi, hasła MQTT albo `link_key`: jeden raz przez USB (`scripts/provision.sh`).

## 4. Most serwisowy TLS-PSK

| Cecha | Wartość |
|---|---|
| Port | 5020 TCP na węźle, tylko po włączeniu **Tryb wgrywania przez Wi-Fi (10 min)** |
| Szyfr | TLS 1.2, `PSK-AES128-GCM-SHA256` |
| Tożsamość | nazwa stacji |
| Klucz | HMAC-SHA256(`link_key`, "fx3u-bridge-5020\|" + stacja) — inny dla każdej stacji |
| Błąd uzgodnienia | rozłączenie i wyłączenie mostu |

## 5. Stan i zadania otwarte (2026-12-05)

| Element | Stan |
|---|---|
| Broker TLS 8883, CA, konta, ACL | działa |
| Węzeł PLC2 na TLS | działa: OTA potwierdzony, MQTT przez TLS, pamięć po poprawce OK, pełny odczyt przez most TLS-PSK OK. `install` i `recover` na tym obrazie czekają na najbliższe prawdziwe wydanie. |
| Węzeł PLC1 | firmware z TLS od 2026-12-04, potwierdzony |
| Port 1883 w LAN | od 2026-12-04 tylko WLED; reszta przez 8883 albo lokalnie |
| Zmiana haseł MQTT | zrobiona 2026-12-05: nowe hasła wszystkich kont (węzły przez USB), stare hasła broker odrzuca |
| Uprawnienia węzła | zawężone 2026-12-04: tylko tematy stanu |
