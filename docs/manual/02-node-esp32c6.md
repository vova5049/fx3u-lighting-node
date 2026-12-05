# ESP32-C6 node in the PLC

**English** · [Polski](../instrukcja/02-wezel-esp32c6.md) <!-- tylko-md -->

The node is a Seeed XIAO ESP32-C6 board. It is in the FX3U PLC, on the programming port board.
Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. Installation position](#1-installation-position)
- [2. Signal path](#2-signal-path)
- [3. Listening and signal relay (MINI-DIN)](#3-listening-and-signal-relay-mini-din)
- [4. What the node does with the PLC](#4-what-the-node-does-with-the-plc)
- [5. Node firmware](#5-node-firmware)
- [6. Node configuration (one time, through USB)](#6-node-configuration-one-time-through-usb)
<!-- /SPIS -->

---

## 1. Installation position

The programming port of the FX3U (MINI-DIN connector) has an interface board **FX3U-IF**. This board has an RS-422
transceiver (IC1; marking on the board: MAX3488ESA, the pinout is the same as SN65HVD32). The node is soldered to
the logic side of this transceiver (3.3 V). The MINI-DIN connector continues to work: you can connect an SC-09 cable
and GX Works2 as before.

![XIAO ESP32-C6 node on the FX3U-IF board](../instrukcja/img/foto-xiao-na-plytce-if.jpg)

Twisted wire pairs go to the pins of IC1. The node gets 3.3 V from the PLC board (3V3 pin of the node).

> **Caution:** the 3V3 pin of the node is also the output of its voltage regulator. When you connect USB-C, the two
> 3.3 V sources are connected together.
> Observation: this was done for short periods with the PLC in operation (PLC2 2026-12-02, PLC1 and PLC2 2026-12-05),
> without a failure. The current between the two regulators is not measured, so this risk is not excluded.
> Practice of the owner: connect USB-C only for the write (program, configuration). After the write, disconnect USB-C
> immediately.
> Safer option at the next opening of the PLC: a connector or a jumper in the 3.3 V wire, disconnected before USB-C.

![FX3U-IF board: wires to IC1](../instrukcja/img/foto-plytka-if-przewody.jpg)

![FX3U-IF board, bottom side: supply wire](../instrukcja/img/foto-plytka-if-spod.jpg)

After installation, the board goes back into the PLC. From the outside, the PLC looks like the original. The USB-C
connector of the node is only for the first write and for the configuration write (Wi-Fi passwords, MQTT account,
link key).

![FX3U-48M PLC in the cabinet](../instrukcja/img/foto-plc-szafa.jpg)

![USB-C cable to the node (first write)](../instrukcja/img/foto-plc-usb.jpg)

## 2. Signal path

![Signal path of the programming port](img/tor-sygnalu.svg)

| Node pin | Function | Connection |
|---|---|---|
| **D1** (GPIO1) | Receives the PLC responses | TX line of the PLC CPU (input D of IC1). Read only. |
| **D2** (GPIO2) | Listens to the requests from MINI-DIN | Output R of IC1. Before the change, this line went directly to the CPU RX. |
| **D3** (GPIO21) | Transmits to the PLC | RX of the PLC CPU, after the cut track. |
| **GND** | Ground | PLC logic ground (GND of IC1). |
| **3V3** | 3.3 V supply | From the FX3U-IF board (wire on the bottom side of the board). |
| **D6** (GPIO16) | not connected | The ROM sends text on this pin at start-up. |

The connection has 5 wires: D1, D2, D3, GND and 3.3 V. There are no resistors and no gates.

The track between output R and the CPU RX is cut. D2 is soldered before the cut (IC1 side), D3 after the cut (CPU
side). Thus each byte to the CPU goes through the node. The PLC responses go without change to MINI-DIN and at the
same time to D1.

## 3. Listening and signal relay (MINI-DIN)

The node listens to line D2. This is the old line "TX from MINI-DIN to the CPU". When there is traffic on it, an
other sender (GX Works2, SC-09 cable) talks to the PLC. When the relay is on, the node:

1. Sends the bytes from D2 to D3 without change, at the same speed. At the moment of a speed change, a byte can be
   lost; GX then sends the frame again. Tested with GX on PLC2: diagnostics, 115 200 bit/s.
2. Stops its own requests. The other sender has priority.
3. Starts its own requests again after 2 s of silence (after GX changed to 115 200 bit/s: after 60 s).
4. Changes its UARTs to 115 200 bit/s when GX sets this speed, and back to 9600 bit/s.

The HA switch **Przekazywanie MINI-DIN (D2→D3)** (MINI-DIN relay) turns the relay on and off. The node keeps the
state in its memory after a restart.

> **Caution:** when the node is off, in reset or writes its own flash memory, the MINI-DIN connector does not work.
> Cause: the cut track. To go back to the original, connect the cut track again and unsolder the D3 wire.

## 4. What the node does with the PLC

| Task | How often | Write to the PLC |
|---|---|---|
| Read of the status window D24..D41 (virtual lamps, Y, epoch, signature) | 100 ms pause between cycles (10 ms during a table write) | no |
| ON/OFF requests for zones from HA and from other PLCs (D36..D39), test clicks (D88..D95) | when there is a request | yes, only these windows |
| Copy of the state of other PLCs (D48 + 8·s) | after a change | yes, only the copy window |
| Link table (D400..D591, commit D592..D594) | after a change, check every 10 min | yes, without STOP |
| PLC clock from NTP (mailbox D80..D87) | difference > 2 s, maximum once in 6 h | yes, only the mailbox |
| Diagnostics: D8000..D8012, clock D8013..D8019, errors D8060..D8069 | periodically (clock every 10 s) | no |
| Program write (STOP, write, RUN) | only after **Instaluj** (install) in HA | yes |

The node does not control the Y outputs directly and does not use FORCE. The own writes of the node go through an
address filter: only the windows in the table above. Exceptions: the program write after **Instaluj** (install), and
the bytes relayed from MINI-DIN and from the service bridge (these are sessions of a different program, for example
GX; the filter does not check them).

## 5. Node firmware

| Item | Description |
|---|---|
| Platform | ESP-IDF 5.5, FreeRTOS, one RISC-V core 160 MHz, 512 KB SRAM, 4 MB flash |
| Core `fxcore` | Plain C without ESP-IDF: programming port protocol, program write and recovery, releases, table, ESP-NOW. Tests on the PC. |
| Partitions | Two firmware slots (`ota_0`, `ota_1`) with return to the previous image. `fxcfg`: configuration and secrets. `fximg`: copies of the PLC program images during a program write. |
| Builds | Build `tx`: transmit, program write, 115 200 bit/s, clock, ESP-NOW. The program write is enabled at compile time (`WRITE_ENABLE`). Without this option, the node has no program write frames; only the D word writes to the windows stay (clock, requests), when these functions are enabled. |
| Health | Free memory monitor (line **HEAP** in the log, with the phase of the minimum), task stacks, error counters. Safe mode after a number of fast restarts. |

## 6. Node configuration (one time, through USB)

The configuration is in the `fxcfg` partition. It is not in the firmware image. A write through USB is necessary
only:

- at the first start-up;
- after a change of the Wi-Fi password, the MQTT password or the link key.

Usual firmware updates go through Wi-Fi (chapter [06-writing-and-updates.md](06-writing-and-updates.md)).

| Key | Meaning |
|---|---|
| `wifi_ssid`, `wifi_pass` (+ 2 spare networks) | Wi-Fi networks. The next network after 3 errors of the previous one. |
| `mqtt_uri`, `mqtt_user`, `mqtt_pass` | Broker and node account. The firmware changes the old address of the home broker `mqtt://<broker>:1883` (written in the firmware) to `mqtts://<broker>:8883`. The firmware refuses a different `mqtt://` address. |
| `station` | Station name, for example `plc1`. Topic prefix `fx3u/<station>/`. |
| `link_key` | Shared 32 B key: signature of the ESP-NOW frames and key of the service bridge. |
| `layout`, `x_count`, `y_count` | Memory layout of the program, number of inputs and outputs in HA. |
| `ntp`, `tz`, `clk_d`, `clk_auto` | Time from NTP, time zone, PLC clock mailbox. |
