# MQTT and Home Assistant

**English** · [Polski](../instrukcja/05-mqtt-i-home-assistant.md) <!-- tylko-md -->

This chapter describes the other side of the communication: the MQTT broker, the node topics and what you see in
Home Assistant. Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. MQTT broker](#1-mqtt-broker)
- [2. Node topics](#2-node-topics)
- [3. Home Assistant: device "FX3U plc1"](#3-home-assistant-device-fx3u-plc1)
- [4. Dashboard "Oświetlenie" (lighting)](#4-dashboard-oświetlenie-lighting)
- [5. Panel "Powiązania" (links, component fx3u_links)](#5-panel-powiązania-links-component-fx3u_links)
- [6. Control from other programs](#6-control-from-other-programs)
<!-- /SPIS -->

---

## 1. MQTT broker

| Parameter | Value |
|---|---|
| Program | Mosquitto 2.0 on a Raspberry Pi (home server) |
| Port for the nodes and the PC | 8883, TLS 1.2 or 1.3, server certificate from the private CA |
| Port 1883 (without TLS) | 127.0.0.1: Home Assistant and the OTA tool on the same computer. From the LAN: only the WLED account (separate password file and ACL). |
| Login | Mandatory. Each node has a separate account. |
| Permissions (ACL) | Table below. |

**Accounts and permissions (status 2026-12-04):**

| Account | Reads | Writes |
|---|---|---|
| Home Assistant | all | all |
| Station node | `fx3u/<its station>/#` | only the state topics of its station (list in §2 "The node publishes", also `station/result`, `bridge/result`, `pins/result`) and `homeassistant/+/fx3u_<station>/#` |
| PC tools (releases, table) | `fx3u/#` | `fx3u/+/program/release`, `fx3u/+/links/table` |
| Firmware OTA | state and log of the nodes | `fx3u/+/firmware/release`, `fx3u/+/cmd/fw` |
| WLED | its prefix `wled/<id>/#` | its prefix |

The node account cannot write `cmd/…` commands or releases. Thus a stolen node password does not give control of
the light.

## 2. Node topics

Prefix of the working topics: `fx3u/<station>/`, for example `fx3u/plc1/state`. HA discovery has the prefix
`homeassistant/`.

**The node publishes:**

| Topic | Content |
|---|---|
| `status` | `online` / `offline` (last will, retained) |
| `state` | JSON: link, RUN, X and Y (bits as a number), scan time, error D8004, other sender, release, port speed |
| `zones/avail` | `online` only with a new image of Y (the zone entities are then available) |
| `vbits` | Virtual lamps of the own station (for HA and WLED) |
| `diag` | PLC diagnostics: battery, power failures, scan min/max, errors D8061..D8068, clock, difference |
| `update/state`, `fw/state` | Update entities: PLC program and node firmware |
| `links/result`, `links/state`, `links/neighbors` | Result of the table write, ESP-NOW counters, neighbors |
| `deploy/state` | State of the service bridge (write mode through Wi-Fi) |
| `log` | Node log: lines **STAT** and **HEAP** approximately every 60 s, errors, command results |

**The node receives:**

| Topic | Who | Content |
|---|---|---|
| `cmd/zone/NN` | HA | `ON` / `OFF` for zone NN |
| `cmd/vbit/<type>/<NN>` | HA | `TOGGLE`: test click without a button (type 1..4, button 00..23) |
| `cmd/install`, `cmd/recover` | HA | Write the program release / repair the PLC |
| `cmd/fw` | HA | Install the node firmware |
| `cmd/deploy` | HA | `ON`: service bridge for 10 min |
| `cmd/service`, `cmd/safe` | HA | Service mode (the node does not talk to the PLC), exit from the safe mode |
| `cmd/bridge`, `cmd/baud`, `cmd/clock`, `cmd/pins`, `cmd/station`, `cmd/layout` | HA | MINI-DIN relay, port speed, clock, swap of D1/D2, station name, memory layout |
| `program/release` | PC (retained) | Signed PLC program release |
| `firmware/release` | PC (retained) | Signed firmware manifest |
| `links/table` | HA (retained) | Signed link table |

Do not publish `cmd/…` commands as retained. The node ignores a retained command for install, repair, firmware,
clock, name, pins and relay. `cmd/baud` and `cmd/service` do not have this check.

## 3. Home Assistant: device "FX3U plc1"

Each station has a device "FX3U <station name>" in HA. The node announces the entities itself (MQTT Discovery).
You do not have to add them manually. The entity names are in Polish; the English meaning is in parentheses.

| Group | Entities |
|---|---|
| Control | **Strefa NN (Yn)** (zone) — light (`light`) for each zone, for example `light.fx3u_plc1_z19` = Y23 (NN decimal, Y octal) |
| State | **RUN**, **Łącze PLC** (PLC link), **Czas skanu** (scan time), **Obcy nadawca** (other sender), **PLC wymaga naprawy** (PLC needs repair), X0..X27 |
| Updates | **Program PLC** (PLC program), **Firmware węzła** (node firmware) (entities `update` with the button **Instaluj** (install)) |
| Service | **Tryb serwisowy** (service mode), **Tryb wgrywania przez Wi-Fi (10 min)** (write mode through Wi-Fi), **Napraw PLC (recover)** (repair PLC), **Przekazywanie MINI-DIN (D2→D3)** (MINI-DIN relay), **Ustaw zegar PLC z NTP** (set the PLC clock from NTP), **Prędkość portu (żądana)** (port speed, requested) |
| Diagnostics | PLC battery, power failures, scan min/max, errors D8061..D8068, PLC clock, **Sąsiedzi ESP-NOW** (ESP-NOW neighbors), **Log węzła** (node log) |

Live logs: **Ustawienia → Urządzenia → MQTT → Konfiguruj → Nasłuchuj tematu** (Settings → Devices → MQTT → Configure →
Listen to a topic), topic `fx3u/<station>/#`.

## 4. Dashboard "Oświetlenie" (lighting)

A generator (`tools/ha_dashboard.py`) makes the dashboard from the names in the station configuration.

- **Przegląd** (overview): a card for each PLC (state, link, table), **Teraz świeci** (on now), zones by rooms.
- Station views: zones and buttons of one PLC.

The panel **Powiązania** (links) is a separate item in the side menu (below).

## 5. Panel "Powiązania" (links, component `fx3u_links`)

The component `fx3u_links` is in Home Assistant (`custom_components/fx3u_links`). It has a panel in the side menu
and the card `fx3u-plc-card`.

| Tab | Task |
|---|---|
| **Mapa** (map) | Buttons and zones of all stations |
| **Tabela** (table) | All link rows |
| **Przyciski (PLC)** (buttons) | Row edit: button, click type, zones, action, reference zone. **Zapisz i wyślij** (save and send) sends the table to the nodes. |
| **WLED** | Links PLC ↔ WLED. **Zapisz** (save) saves the rules in HA. |

The table signature key (P-256) is in the HA configuration directory. It is a different key from the program
release key. The node accepts a table signed with the table key or with the release key.
The panel checks the rows before the save: maximum 96 rows for each station, a unique pair (type, button), a mask
that is not empty, long click only **Włącz** (on) or **Wyłącz** (off).

## 6. Control from other programs

An external program controls a zone in the same way as HA: `cmd/zone/NN` with `ON` or `OFF`. It needs an account
with write permission for this topic in the ACL. For a new program, add a separate account and an ACL entry only
for the necessary topics.

Keep the login data in an options file (`~/.config/mosquitto_pub`, permissions 0600), not in the command line:

```bash
# ~/.config/mosquitto_pub: -h <broker> -p 8883 --cafile <ca.crt> -u <user> -P <pass>
mosquitto_pub -t fx3u/plc1/cmd/zone/04 -m ON
```
