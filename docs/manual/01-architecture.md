# System architecture

**English** · [Polski](../instrukcja/01-architektura.md) <!-- tylko-md -->

House lighting control: Mitsubishi FX3U PLCs, ESP32-C6 nodes, MQTT and Home Assistant.
Status: 2026-12-04. Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. Purpose and main rule](#1-purpose-and-main-rule)
- [2. Overall architecture](#2-overall-architecture)
- [3. System layers](#3-system-layers)
- [4. Data flows in short](#4-data-flows-in-short)
- [5. Technologies](#5-technologies)
- [6. Where to find the details](#6-where-to-find-the-details)
<!-- /SPIS -->

---

## 1. Purpose and main rule

The system controls the lights of a house. The cabinet has Mitsubishi FX3U-48M PLCs (today PLC1 and PLC2).
Doorbell-type push buttons are connected to the **X** inputs. The relays of the lighting zones are connected to the
**Y** outputs.

Main rule: **a button always works through the PLC.** Wi-Fi, the server, Home Assistant and the ESP32-C6 node add
functions, but the local light does not depend on them. When the node, the network or the server does not operate,
the PLC in RUN continues to control the light with the last table. Only the functions of these layers stop: links
between PLCs need both nodes, links with WLED need HA and MQTT. When the table is damaged, the PLC changes to the
1:1 fallback operation (one button = one zone).

The Home Assistant interface of this installation is in Polish. This manual gives the labels on the screen in
**bold**, exactly as they are on the screen, with the English meaning in parentheses.

## 2. Overall architecture

![System architecture](img/architektura.svg)

| Part | Where | Task |
|---|---|---|
| **PLC FX3U-48M** | cabinet, one for each group of rooms | Reads the buttons, finds the click type, executes the link table, controls the lamps. |
| **ESP32-C6 node** | in the PLC, on the programming port board | Connects the PLC to Wi-Fi. Reads the PLC state, writes the table and the requests, writes the program, connects to other nodes through ESP-NOW. |
| **MQTT broker** | Raspberry Pi (home server) | Sends messages between the nodes, Home Assistant, WLED and the service PC. Needs TLS and a login. |
| **Home Assistant** | the same Raspberry Pi | Dashboard **Oświetlenie** (lighting), panel **Powiązania** (links), updates of the PLC program and of the node firmware. |
| **Service PC** | any PC in the network | Prepares and signs the releases of the PLC program and of the firmware. Has the private keys. |
| **WLED** | LED strip controller | Receives commands from HA through MQTT. Its button can control a PLC zone. |

## 3. System layers

Read the system from the bottom to the top. Each layer operates without the layer above it.

| Layer | What it does | What operates without the layer above |
|---|---|---|
| 1. PLC | Buttons, click classifier, link table, outputs | All local control in one PLC |
| 2. ESP32-C6 node | State read, table and request write, ESP-NOW | Links between cabinets (ESP-NOW does not need a broker or HA) |
| 3. MQTT | Message transport with TLS and access control | — |
| 4. Home Assistant | Dashboard, link edit, updates | — |

## 4. Data flows in short

| Event | Path |
|---|---|
| Button click | X → PLC (classifier, table) → Y. The node reads the change → MQTT → HA shows the state. |
| A click controls a lamp in a different cabinet | PLC1 → node 1 → ESP-NOW → node 2 → request in PLC2 → Y in PLC2. |
| Zone on in HA | HA → MQTT → node → ON/OFF request in the PLC → Y. |
| Link change in HA | Panel **Powiązania** → signed table → MQTT → node → write to the PLC without STOP. |
| New PLC program | PC: differences, signature → MQTT → the node checks → HA **Instaluj** (install) → STOP, write, read-back, RUN. |
| New node firmware | PC: signature → MQTT → HA **Instaluj** (install) → the node downloads the image, checks SHA-256, restart. |

## 5. Technologies

| Area | Technology |
|---|---|
| PLC | Mitsubishi FX3U-48M (24 inputs, 24 outputs), ladder program from a Python generator or from GX Works2 |
| PLC tools | Own Python toolchain (compile, read, write, simulator). GX Works2 is not necessary. |
| Node | Seeed XIAO ESP32-C6, ESP-IDF 5.5, FreeRTOS, mbedTLS 3.6, protocol core in plain C (tests on the PC) |
| Radio | Wi-Fi 2.4 GHz (MQTT), ESP-NOW (node to node) |
| Communication | MQTT 3.1.1, Mosquitto 2.0 broker, TLS (minimum 1.2) with a private certificate authority (CA) |
| Interface | Home Assistant: MQTT Discovery, own component `fx3u_links` (panel and card), YAML dashboard from a generator |
| Signatures | ECDSA P-256 (PLC program, firmware, table), HMAC-SHA256 (ESP-NOW), TLS-PSK (service bridge) |
| Remote access | VPN (Headscale/Tailscale) to Home Assistant. The broker is not available from the internet. |

## 6. Where to find the details

| Subject | Chapter |
|---|---|
| Node, soldering, listening and signal relay | [02-node-esp32c6.md](02-node-esp32c6.md) |
| PLC program: inputs, clicks, zones, outputs | [03-plc-logic.md](03-plc-logic.md) |
| Link table and synchronization between PLCs | [04-table-and-plc-network.md](04-table-and-plc-network.md) |
| MQTT topics and Home Assistant | [05-mqtt-and-home-assistant.md](05-mqtt-and-home-assistant.md) |
| PLC program write and node firmware | [06-writing-and-updates.md](06-writing-and-updates.md) |
| Security, certificates and keys | [07-security.md](07-security.md) |
