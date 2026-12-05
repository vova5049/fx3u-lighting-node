# Security, certificates and keys

**English** · [Polski](../instrukcja/07-bezpieczenstwo.md) <!-- tylko-md -->

Rule: the light must work, and an unknown person in the Wi-Fi network must not change the PLC program or control
the light. Each layer has a separate protection. Terms: [08-glossary.md](08-glossary.md).

## Contents

<!-- SPIS -->
- [1. Protection layers](#1-protection-layers)
- [2. TLS certificates: where they are](#2-tls-certificates-where-they-are)
- [3. Signature keys and secrets: where they are](#3-signature-keys-and-secrets-where-they-are)
- [4. TLS-PSK service bridge](#4-tls-psk-service-bridge)
- [5. Status and open tasks (2026-12-05)](#5-status-and-open-tasks-2026-12-05)
<!-- /SPIS -->

---

## 1. Protection layers

| Threat | Protection |
|---|---|
| Interception of passwords and commands in Wi-Fi | MQTT through TLS 1.2+ (port 8883). The node checks the broker certificate with the private CA. Port 1883 without TLS accepts only WLED from the LAN. |
| Unknown MQTT client | Login is mandatory, a separate account for each node, ACL: the node reads only its prefix and writes only state topics (chapter [05-mqtt-and-home-assistant.md](05-mqtt-and-home-assistant.md)). |
| False PLC program | ECDSA P-256 signature. The public key is in the firmware. Check of the station, `seq` and the base image. |
| False firmware | Signed manifest (size, SHA-256, `seq`). Return to the old image without a confirmation. |
| False link table | ECDSA P-256 signature (table key from HA or release key). Only a larger version. |
| False ESP-NOW frames | HMAC-SHA256 with the key `link_key`, frame number, age rule 3 s. |
| Access to the PLC port through the network | Bridge only after it is turned on in HA, 10 min, TLS-PSK (key from `link_key` and the station name). |
| Node error during a program write | Image copies in the flash, marker, **Napraw PLC (recover)** (repair PLC). |
| Accidental write to the PLC | Program write is enabled only in a build with `WRITE_ENABLE`. Address filter: the own writes of the node go only to the D windows. MINI-DIN and the bridge relay the bytes without the filter (the bridge only after it is turned on in HA). |
| Loss of the network or the server | The PLC controls the light itself; damaged table → 1:1 operation. |
| Access from the internet | HA only through VPN; in the VPN, SSH and MQTT 1883 are blocked (tested). The project does not open ports in the router. There was no test from the internet yet. |

## 2. TLS certificates: where they are

| File | Location | Notes |
|---|---|---|
| CA private key | service PC, `~/.config/fx3u-node/ca/` (permissions 0600) | Only there. Do not copy it to the server or to the repository. |
| CA certificate (`ca.crt`) | service PC, broker (`/etc/mosquitto/certs/`), firmware (`firmware/fx3u-node/keys/mqtt_ca.crt`, compiled in) | Valid for 20 years. Public. |
| Server certificate (`server.crt`) | broker, `/etc/mosquitto/certs/` | Valid for 5 years. Names: IP address of the broker and host name. |
| Server key (`server.key`) | broker, `/etc/mosquitto/certs/` (0600, owner `mosquitto`) | — |

The tool `tools/mqtt_tls_ca.py` makes the CA (`init`) and the server certificate (`server`).

**Replacement of the server certificate:**

1. Make a new pair `server.crt` and `server.key` with the same CA (`tools/mqtt_tls_ca.py server`).
2. Copy the two files to the broker, to `/etc/mosquitto/certs/`. Key: permissions 0600, owner `mosquitto`.
3. Restart Mosquitto.

You do not change the nodes (they trust the CA). Do this when the internet works: the node checks the
validity of the certificate with the time from NTP. Without NTP, the node uses the firmware compile date as the
minimum time.

**Replacement of the CA:** needs new firmware in all nodes and a transition image that trusts the two CAs.
Sequence: OTA with the two CAs → new broker certificate from the new CA → OTA with only the new CA. An image that
trusts only the new CA, with the old broker certificate, does not connect to MQTT and goes back to the old image.

## 3. Signature keys and secrets: where they are

| Key / secret | Location | Purpose |
|---|---|---|
| Release private key | service PC, `~/.config/fx3u-node/release-key.pem` (0600) | Signature of the PLC program and of the firmware |
| Release public key | `firmware/fx3u-node/keys/release_pub.bin`, compiled in | Check in the node. New key = new firmware. |
| Link table key | HA configuration directory, `fx3u_links_key.pem` (0600) | Table signature by HA |
| `link_key` (32 B) | `fxcfg` partition of the node; on the PC `firmware/fx3u-node/provision/secrets*.env` (0600, not in git) | ESP-NOW (HMAC), bridge (TLS-PSK) |
| Wi-Fi passwords, MQTT account of the node | `fxcfg` partition of the node; on the PC the files `secrets*.env` (0600, not in git) | Node login |
| MQTT passwords of the PC tools | `~/.config/fx3u-node/*.env` (0600) | Release and test tools |

Rules:

- The secrets are not in the firmware image (they are in the `fxcfg` partition). The build script searches the
  image for the Wi-Fi passwords, the MQTT account and the `link_key` from `provision/secrets.env` (when the file
  exists) and refuses an image with such a value.
- The secrets are never in command arguments (the process list shows them). The tools read them from 0600 files.
- The firmware does not write the secrets to the log (only `set` / `unset`).
- Change of the Wi-Fi password, the MQTT password or `link_key`: one time through USB (`scripts/provision.sh`).

## 4. TLS-PSK service bridge

| Property | Value |
|---|---|
| Port | 5020 TCP on the node, only after **Tryb wgrywania przez Wi-Fi (10 min)** (write mode through Wi-Fi) is on |
| Cipher | TLS 1.2, `PSK-AES128-GCM-SHA256` |
| Identity | station name |
| Key | HMAC-SHA256(`link_key`, "fx3u-bridge-5020\|" + station) — different for each station |
| Handshake error | disconnect and the bridge turns off |

## 5. Status and open tasks (2026-12-05)

| Item | Status |
|---|---|
| Broker TLS 8883, CA, accounts, ACL | in operation |
| PLC2 node on TLS | in operation: OTA confirmed, MQTT through TLS, memory OK after the correction, full read through the TLS-PSK bridge OK. `install` and `recover` on this image wait for the next real release. |
| PLC1 node | firmware with TLS since 2026-12-04, confirmed |
| Port 1883 in the LAN | since 2026-12-04 only WLED; all other clients through 8883 or local |
| MQTT password change | done 2026-12-05: new passwords for all accounts (nodes through USB), the broker refuses the old passwords |
| Node permissions | limited 2026-12-04: only state topics |
