# fx3u-lighting-node

**English** · [Polski](README.pl.md) <!-- tylko-md -->

House lighting control with **Mitsubishi FX3U** PLCs. Each PLC has a small **XIAO ESP32-C6** node, soldered to the
programming port (today PLC1 and PLC2). The node connects the PLC to **MQTT** and **Home Assistant**, connects the
PLCs to each other through **ESP-NOW** and writes new PLC programs through Wi-Fi.

![System architecture](docs/manual/img/architektura.svg)

## Main features

- **A button always works through the PLC.** Wi-Fi, the server and HA add functions, but the local light does not
  depend on them. When the table is damaged, the PLC operates 1:1 (button = zone).
- **1x, 2x, 3x and long clicks** for each button. The PLC finds the click type.
- **Link table in the PLC**, edited in an HA panel. A change does not need STOP and takes 1.8–1.9 s.
- **Links between cabinets** through ESP-NOW, without a broker and without HA.
- **PLC program write without a cable and without GX Works2:** signed release, decision in HA, STOP, write,
  full read-back, RUN; repair after an interrupted write.
- **Firmware update through Wi-Fi** with return to the previous image.
- **Security:** MQTT through TLS with a private CA, accounts and ACL, ECDSA P-256 signatures, HMAC for ESP-NOW,
  TLS-PSK for the service bridge.
- **The MINI-DIN connector continues to work:** the node listens to the line from MINI-DIN and sends it to the CPU
  when GX Works2 or an SC-09 cable talks to the PLC (function on/off in HA).

![XIAO ESP32-C6 node on the programming port board of the FX3U](docs/instrukcja/img/foto-xiao-na-plytce-if.jpg)

## Documentation

The manual is also available as PDF: [manual-fx3u-lighting.pdf](docs/manual/manual-fx3u-lighting.pdf).
Polish original: [docs/instrukcja/](docs/instrukcja/).

| Chapter | Contents |
|---|---|
| [1. System architecture](docs/manual/01-architecture.md) | Parts, layers, data flows, technologies |
| [2. ESP32-C6 node in the PLC](docs/manual/02-node-esp32c6.md) | Installation, photos, signal path, listening and relay, firmware, configuration |
| [3. PLC program logic](docs/manual/03-plc-logic.md) | Inputs X → M, classifier, virtual lamps, zones, outputs Y, 1:1 operation |
| [4. Link table and synchronization](docs/manual/04-table-and-plc-network.md) | Table write during operation, row format, ESP-NOW, WLED |
| [5. MQTT and Home Assistant](docs/manual/05-mqtt-and-home-assistant.md) | Broker, topics, entities, dashboard, panel **Powiązania** (links) |
| [6. Program write and updates](docs/manual/06-writing-and-updates.md) | PLC program, repair, firmware OTA, service bridge |
| [7. Security](docs/manual/07-security.md) | Protection layers, certificates, keys, status |
| [8. Glossary](docs/manual/08-glossary.md) | Terms |

## Repository structure

| Directory | Contents |
|---|---|
| `stations/` | Station configuration (inputs, zones, names), generated programs (`out/`), release records |
| `tools/` | Program generator, releases (`plc_release.py`, `fx_release.py`), OTA, table, CA, MQTT tests, HA dashboard |
| `firmware/fx3u-node/` | Node firmware (ESP-IDF 5.5): `main/` (tasks, MQTT), `components/fxcore/` (plain C, host tests) |
| `ha/custom_components/fx3u_links/` | Home Assistant component: panel **Powiązania** (links), PLC card |
| `docs/` | Manual (PL and EN), modules, schematics, instruction qualification, I/O maps |
| `tests/` | Python tests (`pytest tests`) |

The manual, the glossary and this file have an English version. Module notes (`docs/modules/`), I/O maps, the HA
labels and the code comments are in Polish.

The FX3U toolchain code (compiler, programming port client, simulator) is in a separate repository,
`plc-workbench`. This repository has a pinned package with a SHA-256 check (`artifacts/fx3u-toolkit/`).

## Commands

```bash
python3 tools/generate_all.py                     # station programs → stations/out/
pytest tests                                      # tool tests
firmware/fx3u-node/scripts/host_test.sh           # firmware core tests on the PC
firmware/fx3u-node/scripts/build.sh tx            # node firmware
python3 tools/build_instrukcja.py --lang en       # PDF of the English manual (see below)
```

The PDF generator is not part of the public repository: there, `tools/build_instrukcja.py` needs
`INSTRUKCJA_PDF_GEN` (path to the generator). The finished PDF files are in the repository.

## Status (2026-12-05)

Two stations (PLC1, PLC2) operate with the link table. Both nodes have firmware with TLS. The MQTT port without
TLS accepts only WLED from the LAN. The MQTT passwords were changed after the TLS deployment.
