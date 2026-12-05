# PLC program logic

**English** · [Polski](../instrukcja/03-logika-plc.md) <!-- tylko-md -->

A Python generator makes the PLC program. The generator reads the station configuration and makes a ladder
program (IL). PLC1 and PLC2 have the same code with a table interpreter; only the data is different. The generator
can also make a station without the interpreter (fixed assignments, for example PLC3).
Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. Path from the button to the lamp](#1-path-from-the-button-to-the-lamp)
- [2. Click classifier](#2-click-classifier)
- [3. Table row actions](#3-table-row-actions)
- [4. External requests](#4-external-requests)
- [5. 1:1 fallback operation](#5-11-fallback-operation)
- [6. Control words](#6-control-words)
- [7. Automatic off](#7-automatic-off)
- [8. Program sources](#8-program-sources)
<!-- /SPIS -->

---

## 1. Path from the button to the lamp

![PLC program logic](img/logika-plc.svg)

| Step | PLC devices | Description |
|---|---|---|
| 1. Input | X0..X27 | Doorbell-type push button, 24 V DC. Octal numbers. |
| 2. Intermediate bit | M (from the input map) | Each X has its M bit. The subsequent logic reads only M, never X. A wiring change = a change of one line in the map. |
| 3. Classifier | 100 ms timers | Finds 1x, 2x, 3x and long click. |
| 4. Virtual lamp | M512 + 128·s + 32·(t−1) + b | One bit for button b and click type t in station s. It changes state after each click. |
| 5. Table row | D206..D397 | Tells which zones to change and how. Chapter [04-table-and-plc-network.md](04-table-and-plc-network.md). |
| 6. Zone state bit | M364..M387 | Zone z = bit M(364 + z). The buttons, HA and other PLCs change this bit. |
| 7. Output | Y0..Y27 | `LD M(364+z)` → `OUT Y`. One coil for each Y. |

## 2. Click classifier

| Type | Code t | How the classifier finds it |
|---|---|---|
| Single (1x) | 1 | One push, then 400 ms of silence |
| Double (2x) | 2 | Two pushes, the pause between them is shorter than 400 ms |
| Triple (3x) | 3 | Three or more pushes with pauses shorter than 400 ms |
| Long | 4 | Hold for 2 s (reported while the button is held) |

The thresholds are the same for all buttons (`WINDOW` and `LONG_PRESS` in the station configuration). The
classifier was tested on a physical button. Each next push starts the 400 ms window again. A short click is ready
400 ms after the last release of the button.

## 3. Table row actions

| Action | Code | Result for the zones in the mask |
|---|---|---|
| Toggle | 0 | Each zone changes state. |
| On | 1 | All zones ON. |
| Off | 2 | All zones OFF. |
| Group | 3 | Reference zone ON → all OFF. Reference zone OFF → all ON. |

A long click has only the actions **Włącz** (on) and **Wyłącz** (off). Example: a long click at the exit turns off
the full floor.

The PLC executes one row in one scan (approximately 2 ms). When a number of clicks wait, the rows execute in the
subsequent scans, in the sequence of the row number.

## 4. External requests

| Words | Who writes | Meaning |
|---|---|---|
| D36..D37 | node | ON request for zones 0..23 (bit = zone) |
| D38..D39 | node | OFF request for zones 0..23 |
| D40 | PLC | Counter: +1 in each scan with a request that is not zero |
| D88..D95 | node | Toggle of a virtual lamp (click test without a button) |

The PLC reads the requests in each scan and sets them to zero. When ON and OFF are for the same zone in the same
scan, **OFF wins**. A request from the STOP time has no effect: at start-up (M8002) the PLC sets D36..D39 to zero.

## 5. 1:1 fallback operation

When **D621 ≠ 3** (no table, incorrect header, incorrect sum, or the sum is not yet calculated after a table
change), a 1x click toggles the zone with the button number (button 5 → zone 5). A valid table with an empty row
does nothing for this click. Other click types do nothing. The light works also without the node, without Wi-Fi
and without HA. The node writes the table again when it is back.

| D621 | Meaning |
|---|---|
| 3 | Header correct and sum correct. The PLC uses the table. |
| 1 | Header correct, sum incorrect or not yet calculated (192 scans after a change). 1:1 operation. |
| 0 | No table or incorrect header. 1:1 operation. |

## 6. Control words

| Words | Meaning |
|---|---|
| D24..D31 | Image of the own virtual lamps (2 words for each click type) |
| D32..D33 | Image of the outputs Y0..Y27 |
| D34 | Epoch: increases at each transition to RUN |
| D35 | Program signature 22099. 0 = STOP or a program without this logic. The node writes only at 22099. |
| D41 | Program capabilities: bit 0 clock mailbox, bit 1 virtual lamps, bit 2 link table |
| D48 + 8·s | Copy of the virtual lamps of station s (the node writes it) |
| D80..D87 | Clock mailbox: date and time from NTP, the PLC executes `TWR` |
| D200 | Epoch in the latched memory: +1 at each RUN (M8002), copy in D34 |
| D202..D205 | Table header: marker, 16-bit version, NOT version, sum |

## 7. Automatic off

Each zone can have the option "off after N hours of continuous operation" (`AUTO_OFF_HOURS`). The counter is in
the PLC, thus it works also without the network. By default, the option is off.

## 8. Program sources

| Source | When | Note |
|---|---|---|
| Generator (`stations/config.py` → `tools/build_station.py` → CSV) | Usual operation | The names of the zones, buttons and rooms are also in the configuration. |
| GX Works2 project (`.gxw`) | Manual change in GX | A private plug-in `gxw_tool.py` reads `.gxw` without GX (it is not in the public repository). |

Each source goes to the PLC in the same way: through a signed release (chapter
[06-writing-and-updates.md](06-writing-and-updates.md)). Before the release, you can check the program in the
offline simulator (scan by scan).
