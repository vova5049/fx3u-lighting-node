# Link table and synchronization between PLCs

**English** · [Polski](../instrukcja/04-tabela-i-siec-plc.md) <!-- tylko-md -->

The link table tells what each click does. It is data in the PLC, not code. A table change does not need a new
program and does not stop the PLC. Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. Two types of links](#1-two-types-of-links)
- [2. Table write to the PLC (change during operation)](#2-table-write-to-the-plc-change-during-operation)
- [3. Row format in the PLC](#3-row-format-in-the-plc)
- [4. State synchronization between PLCs (ESP-NOW)](#4-state-synchronization-between-plcs-esp-now)
- [5. Links with WLED](#5-links-with-wled)
<!-- /SPIS -->

---

## 1. Two types of links

| Type | Example | Who executes |
|---|---|---|
| **In the same cabinet** (section `plc`) | Button X10, 1x → group Y4, Y5, Y6 in the same PLC | PLC (table interpreter). Works without the node. |
| **Between cabinets** (section `links`) | Button in PLC1, long → off for zones in PLC2 | The nodes through ESP-NOW. Works without the broker and without HA. |
| **With WLED** | Button X23, 2x → toggle the LED strip | Home Assistant through MQTT. |

You edit all links in one location: the HA panel **Powiązania** (links).

## 2. Table write to the PLC (change during operation)

![Link table: write path and ESP-NOW](img/tabela-synchronizacja.svg)

1. Change the rows in the panel **Powiązania** (links), tab **Przyciski (PLC)** (buttons). Click
   **Zapisz i wyślij** (save and send).
2. HA makes a separate table for each station, signs it (ECDSA P-256) and publishes it as retained
   `fx3u/<station>/links/table`. The version always increases.
3. The node checks the signature (table key from HA or release key), the station name in section `plc` and the
   version. It refuses an older or equal version.
4. The node writes 192 words to the staging area D400..D591 (6 packets of 32 words). The PLC continues to
   operate (RUN).
5. The node reads the staging area back and compares it word by word.
6. The node writes the commit D592..D594 in one frame: sum, version, RUN epoch.
7. In one scan, the PLC copies the area to D206..D397, sets the header and sets D593 to zero.
8. The PLC calculates the table sum during 192 scans (approximately 0.4 s). During this time, D621 = 1 and the
   1:1 operation is active.
9. The node reads the header, the full table and D621. The result goes to HA (`links/result`), for example
   "tabela PLC ver 23, D621=3 (zapis)".

Time from table receipt to D621 = 3: 1.8 s (PLC1) and 1.9 s (PLC2), measured 2026-12-03. The buttons work
during this time. A click while the sum is calculated executes in the 1:1 operation.

**Protection against errors:**

- read error, connection loss, STOP or epoch change during the write → the full transaction starts again;
- 3 failed attempts → log entry and a pause of 60 s, then a new attempt that starts with a check of the header
  and the image; when the response to the commit was lost, the PLC possibly accepted the new table already — the
  node checks this;
- every 10 min and after each RUN, the node compares the full table in the PLC and repairs it.

## 3. Row format in the PLC

Row r = 24·(t − 1) + b (t = click type 1..4, b = button 0..23). Two words for each row:

| Word | Bits | Meaning |
|---|---|---|
| D206 + 2r | 0..15 | Zones 0..15 |
| D207 + 2r | 0..7 | Zones 16..23 |
| D207 + 2r | 8..9 | Action: 0 toggle, 1 on, 2 off, 3 group |
| D207 + 2r | 10..14 | Reference zone (group only) |

Mask 0 = empty row. 96 rows = 192 words. Header D202 = 18008 ("FX"), D203 = 16-bit version (the table in MQTT
has a separate 32-bit counter), D204 = NOT version, D205 = sum.

## 4. State synchronization between PLCs (ESP-NOW)

Each node:

1. Reads the status window D24..D41 from the PLC (100 ms pause between cycles).
2. Sends a **STATE** frame (72 B) through ESP-NOW: station name, start counter, frame number, epoch, age of the
   last change, 8 words of virtual lamps. The frame has an HMAC-SHA256 tag (16 B) with the key `link_key`.
3. Sends the frame again every 2 s without a change, and immediately after a change.

A different node, after it receives the frame:

- checks the signature and the frame number (protection against a repeated old frame);
- writes a copy of the lamps to its PLC (D48 + 8·s);
- for the rows "between cabinets": a change of a lamp of the sender → ON/OFF request in its PLC (D36..D39).

| Rule | Why |
|---|---|
| A change older than 3 s = new base, no action | After a restart or a radio interruption, an old change does not toggle the light. |
| Silence longer than 3.5 s = new base | The same after a loss of radio range. |
| Signature D35 ≠ 22099 → the node does not write to the PLC | PLC in STOP or with a different program. |
| Request words empty and D40 without change → up to 2 repetitions. Words still set after 1 s → stop the wait | The PLC did not accept the request or does not scan. |

Actions between cabinets: **toggle**, **on**, **off**, **follow** (the zone has the state of the lamp of the
sender).

**Radio condition:** all nodes must operate on the same 2.4 GHz channel (one access point, or access points on
the same fixed channel). The ESP-NOW frames go directly between the nodes, without the broker. Operation with
the router off is not tested yet.

## 5. Links with WLED

WLED has no node. Home Assistant executes these rows:

| Direction | How it works |
|---|---|
| PLC → WLED | Change of a virtual lamp (`fx3u/<st>/vbits`) → JSON command on `wled/<id>/api`: toggle, on, off, preset, effect, preset cycle. |
| WLED → PLC | WLED button (`wled/<id>/button/<n>`: short, long, double) → `fx3u/<st>/cmd/zone/NN` ON/OFF. |

Clicks during the start of HA are lost: the first image of the lamps after the start is the base, not a change.
The links PLC ↔ PLC continue to work during this time.
