# Glossary

**English** · [Polski](../instrukcja/08-slownik.md) <!-- tylko-md -->

Meaning of the words and abbreviations used in this manual.

| Term | Meaning |
|---|---|
| ACL | List of broker permissions: which account reads and writes which topics. |
| Action | What a table row does with the zones: toggle, on, off, group. |
| Broker | MQTT server (Mosquitto). It sends messages between clients. |
| CA | Private certificate authority. It signs the broker certificate. The node trusts only this CA. |
| Epoch | Counter of PLC transitions to RUN (D34). A new epoch = a new base state. |
| ESP-NOW | Espressif radio from node to node, without a broker. The nodes must use the same channel. |
| Classifier | Part of the PLC program that finds the click type: 1x, 2x, 3x, long. |
| Virtual lamp | M bit for a pair (button, click type). It changes state after each click. |
| Service bridge | Access of PC tools to the programming port through Wi-Fi, TLS-PSK, port 5020. |
| MQTT | Publish/subscribe message protocol. |
| Other sender | A different device on the programming port (GX Works2, SC-09 cable). |
| OTA | Update of the node firmware through Wi-Fi. |
| 1:1 operation | Fallback operation of the PLC without the table: a 1x click toggles the zone with the button number. |
| MINI-DIN relay | The node sends the bytes from line D2 to line D3 when an other sender talks to the PLC. |
| Retained | A message that the broker keeps and gives to each new subscriber. |
| `seq` | Sequence number of a release. The node accepts only a number larger than the last accepted one (a rollback does not decrease it). |
| Station | One PLC with its node, for example `plc1`. Topic prefix `fx3u/<station>/`. |
| Zone | One Y output with a lamp. Zone z = state bit M(364 + z). |
| Link table | Data in the PLC: what each click does. Edit it in the HA panel **Powiązania** (links). |
| TLS-PSK | TLS with a shared key instead of a certificate. |
| Node | XIAO ESP32-C6 board in the PLC with the `fx3u-node` firmware. |
| Release | Signed package: PLC program or firmware manifest. |
| Commit (table) | Write of D592..D594 after the staging area is checked. The PLC then copies the table. |
| Marker | Record in the node memory while a program is written. After a reset it needs a repair (recover). |
| Cut R track | The PCB track from the R output of IC1 to the CPU RX input is cut. D2 is before the cut, D3 is after it. |
