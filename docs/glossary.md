# Glossary (ASD-STE100) — English manual

**English** · [Polski](slownik.md) <!-- tylko-md -->

File for authors of the English manual. It is not part of the manual. Polish source: `docs/slownik.md`.
One term has one meaning. Use the term from column 1. Column "PL" gives the Polish term. Column "Avoid" is only
for authors. `tools/build_instrukcja.py --lang en` makes the chapter "Glossary" (`docs/manual/08-glossary.md`) from
this table.

| Term | Meaning | PL | Avoid |
|---|---|---|---|
| ACL | List of broker permissions: which account reads and writes which topics. | ACL | MQTT permissions (in general) |
| Action | What a table row does with the zones: toggle, on, off, group. | Akcja | operation, command |
| Broker | MQTT server (Mosquitto). It sends messages between clients. | Broker | MQTT server, hub |
| CA | Private certificate authority. It signs the broker certificate. The node trusts only this CA. | CA | root, root certificate |
| Epoch | Counter of PLC transitions to RUN (D34). A new epoch = a new base state. | Epoka | PLC session |
| ESP-NOW | Espressif radio from node to node, without a broker. The nodes must use the same channel. | ESP-NOW | Wi-Fi direct |
| Classifier | Part of the PLC program that finds the click type: 1x, 2x, 3x, long. | Klasyfikator | click detector |
| Virtual lamp | M bit for a pair (button, click type). It changes state after each click. | Lampka wirtualna | vbit (in text for people) |
| Service bridge | Access of PC tools to the programming port through Wi-Fi, TLS-PSK, port 5020. | Most serwisowy | tunnel |
| MQTT | Publish/subscribe message protocol. | MQTT | — |
| Other sender | A different device on the programming port (GX Works2, SC-09 cable). | Obcy nadawca | master, collision |
| OTA | Update of the node firmware through Wi-Fi. | OTA | remote flashing |
| 1:1 operation | Fallback operation of the PLC without the table: a 1x click toggles the zone with the button number. | Praca 1:1 | default mode |
| MINI-DIN relay | The node sends the bytes from line D2 to line D3 when an other sender talks to the PLC. | Przekazywanie MINI-DIN | repeater, relay output (that is Y) |
| Retained | A message that the broker keeps and gives to each new subscriber. | Retained | persistent message |
| `seq` | Sequence number of a release. The node accepts only a number larger than the last accepted one (a rollback does not decrease it). | `seq` | version (that is text for people) |
| Station | One PLC with its node, for example `plc1`. Topic prefix `fx3u/<station>/`. | Stacja | controller (when it is the name) |
| Zone | One Y output with a lamp. Zone z = state bit M(364 + z). | Strefa | circuit, channel |
| Link table | Data in the PLC: what each click does. Edit it in the HA panel **Powiązania** (links). | Tabela powiązań | map, button configuration |
| TLS-PSK | TLS with a shared key instead of a certificate. | TLS-PSK | — |
| Node | XIAO ESP32-C6 board in the PLC with the `fx3u-node` firmware. | Węzeł | module, ESP, sniffer |
| Release | Signed package: PLC program or firmware manifest. | Wydanie | bundle |
| Commit (table) | Write of D592..D594 after the staging area is checked. The PLC then copies the table. | Zatwierdzenie | apply |
| Marker | Record in the node memory while a program is written. After a reset it needs a repair (recover). | Znacznik | flag |
| Cut R track | The PCB track from the R output of IC1 to the CPU RX input is cut. D2 is before the cut, D3 is after it. | Przecięta ścieżka R | broken line |
