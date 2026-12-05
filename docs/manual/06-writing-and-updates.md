# PLC program write and firmware update

**English** · [Polski](../instrukcja/06-wgrywanie-i-aktualizacje.md) <!-- tylko-md -->

You change the PLC program and the node firmware without a cable and without GX Works2. Each release has a
signature. A person starts the install of a program release in Home Assistant. Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. What you can change and how](#1-what-you-can-change-and-how)
- [2. PLC program write](#2-plc-program-write)
- [3. Repair after an interrupted write (recover)](#3-repair-after-an-interrupted-write-recover)
- [4. Node firmware update (OTA)](#4-node-firmware-update-ota)
- [5. Service bridge (PC tools through Wi-Fi)](#5-service-bridge-pc-tools-through-wi-fi)
- [6. Program change in RUN (online change)](#6-program-change-in-run-online-change)
<!-- /SPIS -->

---

## 1. What you can change and how

| Change | PLC STOP | Path | Chapter |
|---|---|---|---|
| Button links (table) | no, approximately 1.9 s | HA panel **Powiązania** (links) → **Zapisz i wyślij** (save and send) | [04-table-and-plc-network.md](04-table-and-plc-network.md) |
| Zone ON/OFF, test click | no | Zone entity in HA, `cmd/zone`, `cmd/vbit` | [05-mqtt-and-home-assistant.md](05-mqtt-and-home-assistant.md) |
| PLC clock | no | Button **Ustaw zegar PLC z NTP** (set the PLC clock from NTP) or automatic | — |
| PLC program | yes; the time depends on the number of blocks and on the speed (1 block: approximately 19 s from the command to RUN) | Signed release → HA **Program PLC** → **Instaluj** (install) | this chapter, §2 |
| Node firmware | no (the PLC operates) | Signed manifest → HA **Firmware węzła** (node firmware) → **Instaluj** (install) | this chapter, §4 |

## 2. PLC program write

![PLC program write](img/wydanie-programu.svg)

**Preparation (service PC):**

1. Prepare the source: CSV from the generator (`stations/out/PLCn.csv`). Only a private plug-in `gxw_tool.py`
   reads a GX Works2 project (`.gxw`) (it is not in the public repository).
2. Do step 1. The tool compiles the image, shows the differences from the program that the node reports from the
   PLC, and a token:

   ```bash
   python3 tools/plc_release.py release SOURCE --station plc1
   ```

3. Read the differences. When they are correct, do step 2 with the token:

   ```bash
   python3 tools/plc_release.py release SOURCE --station plc1 --approve TOKEN --publish
   ```

4. The tool signs the release with the private key (ECDSA P-256), publishes it as retained
   `fx3u/<station>/program/release` and writes a record in `stations/releases/`. Commit the record.

**First release (new installation):** without a retained release, `plc_release.py` refuses (there is no base).
Make the first release manually, one time for each station:

1. Read the current program through the service bridge (§5): `fx_cli.py backup … --out-dir backup-plc`.
   The file `backup-plc/program.bin` has the full program window (32 000 B).
2. Compile the new program and fill it with `0xFF` bytes to the same size:

   ```bash
   python3 tools/fx_cli.py compile-csv --experimental stations/out/PLC1.csv new.bin
   python3 -c "d = open('new.bin', 'rb').read()
   open('new-32k.bin', 'wb').write(d.ljust(32000, b'\xff'))"
   ```

3. Sign and publish (`--seq 1`, base = the read from item 1; `PC_ACCOUNT.env` = account file of the PC tools):

   ```bash
   python3 tools/fx_release.py make --station plc1 --layout observed_16k \
       --seq 1 --version v1 --out release.bin \
       --base backup-plc/program.bin --image new-32k.bin \
       --publish fx3u/plc1/program/release \
       --mqtt-env ~/.config/fx3u-node/PC_ACCOUNT.env
   ```

Next releases: `plc_release.py` (above).

**Check in the node (automatic):**

- the signature agrees with the public key compiled into the firmware;
- station name, memory layout, `seq` number larger than the last installed one;
- base image of the release = image read now from the PLC (SHA-256). A different program in the PLC = refusal.

**Install (Home Assistant):**

1. Open the entity **Program PLC** (PLC program). Check the available version: 12 hex characters (short SHA-256 of the image)
   that the tool gave in step 2. The version text of the release is a separate field.
2. Click **Instaluj** (install).
3. The node writes a copy of the base image and of the new image to the flash, checks them and sets the marker.
4. The node stops the PLC (STOP) and checks STOP with a read.
5. The node writes only the changed blocks. It reads back each block.
6. The node reads the full image and compares it byte by byte.
7. The node starts the PLC (RUN), reads the full image and the CPU mode again (for the 16k layout also the
   program sum).
8. The node writes `seq`, then erases the marker and publishes a report in HA. When the `seq` write fails, the
   marker stays.

Error in steps 4–7: the node tries to restore the old image itself (write of the changed blocks, read, RUN).

> **Caution:** during STOP, the Y outputs are off and the light does not work. After RUN, turn on the zones that
> were on before the write.

**Rollback:** make a new release from the old source (the previous CSV or `stations/releases/…/program.csv`). The
`seq` number always increases, thus an old release does not come back by itself.

## 3. Repair after an interrupted write (recover)

When the node loses power in steps 4–6, the PLC can have a mixed program and stay in STOP. After the restart, the
node sees the marker and **does nothing by itself**. HA shows **PLC wymaga naprawy** (PLC needs repair).

Click **Napraw PLC (recover)**. The node reads the PLC and compares it with the two copies in the flash:

| PLC state | Action |
|---|---|
| New image, RUN | The write was successful. `seq` write, marker erased. |
| Old image, RUN | Final state = old program (the write did not start, or the old image came back). Marker erased. |
| New or old image, STOP | RUN, check read, marker erased. |
| Mixed image (only the written blocks) | Checked STOP, write of the old image, read, RUN. |
| 16k layout: incorrect sum of the new image / of the old image | Write of the old image / refusal. |
| Change outside the written blocks | Refusal. A different person or tool changed the program. The marker stays. |

## 4. Node firmware update (OTA)

**Service PC:**

```bash
firmware/fx3u-node/scripts/build.sh tx
# without --install: publish only; with --install: cmd/fw immediately
tools/fx_node_ota.sh plc1 build-tx
```

The script copies the image to the HTTP server in HA, signs the manifest (`seq` number, size, SHA-256, image
address) and publishes it as retained `fx3u/<station>/firmware/release`.

**Home Assistant:** entity **Firmware węzła** (node firmware) → **Instaluj** (install).

**Node:**

1. Checks the manifest signature, the station name, the image flags, and that `seq` is larger than the stored
   `fw_seq`.
2. Downloads the image to the free slot (maximum 300 s), calculates SHA-256 during the download, checks the size
   and the project name.
3. Writes `fw_seq` (a rollback does not decrease it: a new attempt needs a larger `seq`), changes the boot slot,
   restart.
4. The new image is **confirmed** when: more than 120 s passed, the PLC task did a minimum of 3 cycles, the minimum
   free memory is ≥ 16 384 B, the pins are OK and the node connected to MQTT.
5. Without a confirmation in 10 min (for any cause), or after a restart before the confirmation, the bootloader
   goes back to the old image.
6. Check the result: the image identifier (`build=`) in the line **STAT** of the entity **Log węzła** (node log),
   and the entry "OTA image confirmed" in the log.

Nodes with old firmware do not accept an image with program write (`WRITE_ENABLE`). For these nodes, first install
an intermediate image (`FX3U_TX_WRITE=n scripts/build.sh tx`), then the correct image.

The image goes through HTTP. The signed SHA-256 gives the integrity, not the channel.

## 5. Service bridge (PC tools through Wi-Fi)

The bridge gives the PC tools access to the programming port through Wi-Fi (read, program copy, diagnostics).

1. In HA, turn on **Tryb wgrywania przez Wi-Fi (10 min)** (write mode through Wi-Fi).
2. On the PC, start the TLS-PSK proxy. It takes the key from the node configuration file:

   ```bash
   python3.13 tools/bridge_psk_proxy.py --node NODE_IP \
       --secrets firmware/fx3u-node/provision/secrets-plc1.env
   ```

3. Connect the tool to `socket://127.0.0.1:5020`, for example:

   ```bash
   python3 tools/fx_cli.py backup --port socket://127.0.0.1:5020 \
       --wire-log backup-wire.jsonl --out-dir backup-plc
   ```

   The log file and the output directory must be new.

The node accepts clients only from the same subnet, one at a time. The TLS handshake must end in 5 s. An incorrect
key disconnects and turns off the bridge. 120 s without activity also ends the session. During the session, the
node stops its own PLC requests and the MINI-DIN relay. After 10 min, the bridge turns off by itself.

Test status: TLS-PSK authentication tested on the board (incorrect key, incorrect identity, good session). Full
copy of PLC2 through the bridge (program 32 000 B, latched values): 95 s, the PLC was in RUN all the time, the
program agrees with git.

## 6. Program change in RUN (online change)

The toolkit has the command `fx_cli.py online-change`: replacement of one program block (up to 64 B) without STOP,
with a SHA-256 check of the program before the change. This is a service tool (cable or bridge). The node does not
use it for releases: a release always does STOP, full write and full read-back.
