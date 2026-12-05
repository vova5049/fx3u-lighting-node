#!/usr/bin/env bash
# D21: wireless firmware update of an fx3u-node (no USB).
#   tools/fx_node_ota.sh plc1 [build-tx|build] [--install] [--watch SECONDS]
# Steps: signed FXF1 release (fx_release.py firmware, next seq) -> image to HA /local on broker-host
# -> release retained on fx3u/<st>/firmware/release -> optional cmd/fw install -> optional log watch.
# Secrets: ~/.config/fx3u-node/release-key.pem locally; MQTT login of the account fx3u-ota (ACL fx3u/#)
# only in ~/.config/mosquitto_{pub,sub} (0600) on broker-host: no password in any process argument.
set -euo pipefail
ST="${1:?usage: fx_node_ota.sh STATION [BUILD_DIR] [--install] [--watch S]}"
shift
BUILD=build-tx
[[ $# -gt 0 && "$1" != --* ]] && { BUILD="$1"; shift; }
INSTALL=0 WATCH=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --install) INSTALL=1 ;;
    --watch) WATCH="${2:-}"; [[ "$WATCH" =~ ^[0-9]+$ ]] || { echo "--watch needs seconds"; exit 1; }; shift ;;
    *) echo "unknown option $1"; exit 1 ;;
  esac
  shift
done
[[ "$ST" =~ ^[a-z0-9_-]{1,16}$ ]] || { echo "bad station"; exit 1; }
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
B="$REPO/firmware/fx3u-node/$BUILD"
CFG="$HOME/.config/fx3u-node"
HUB=(ssh -o BatchMode=yes -o HostKeyAlias=broker-host user@192.0.2.226)
URL="http://192.0.2.226/local/fx3u-node/$ST.bin"
[[ -f "$B/fx3u_node.bin" && -f "$B/SHA256SUMS" ]] || { echo "no build in $B"; exit 1; }
( cd "$B" && sha256sum --quiet -c SHA256SUMS ) || { echo "REFUSED: image differs from SHA256SUMS"; exit 1; }
if [[ "${FX3U_TX_WRITE:-y}" != n ]] && ! grep -q '^CONFIG_FX3U_WRITE_ENABLE=y' "$B/sdkconfig"; then echo "REFUSED: tx build without WRITE (owner 2026-12-02)"; exit 1; fi
for pat in ; do  # owner 2026-12-02: write frames allowed
  if grep -aq -- "$pat" "$B/fx3u_node.bin"; then echo "REFUSED: '$pat' in image"; exit 1; fi
done
# seq: monotonic per station, kept outside the repo
SEQF="$CFG/fw_seq-$ST"
SEQ=$(( $(cat "$SEQF" 2>/dev/null || echo 0) + 1 ))
REL="$(mktemp)"
trap 'rm -f "$REL"' EXIT
python3 "$REPO/tools/fx_release.py" firmware --build "$B" --station "$ST" --seq "$SEQ" --url "$URL" --out "$REL"
# private temp dir on broker-host; image first (the node downloads it only after the release)
RT=$("${HUB[@]}" 'mktemp -d')
[[ "$RT" =~ ^/tmp/tmp\.[A-Za-z0-9]+$ ]] || { echo "bad remote temp dir"; exit 1; }
scp -q -o BatchMode=yes -o HostKeyAlias=broker-host "$B/fx3u_node.bin" "$REL" "user@192.0.2.226:$RT/"
RELN=$(basename "$REL")
# any remote failure stops the script before fw_seq is stored
"${HUB[@]}" "set -e; trap 'rm -rf $RT' EXIT
sudo -n install -d -m 755 /srv/homeassistant/config/www/fx3u-node
sudo -n install -m 644 $RT/fx3u_node.bin /srv/homeassistant/config/www/fx3u-node/$ST.bin
mosquitto_pub -q 1 -r -t fx3u/$ST/firmware/release -f $RT/$RELN
sleep 2
timeout 3 mosquitto_sub -t fx3u/$ST/fw/state -C 1 -W 3 || true
if [ $INSTALL = 1 ]; then mosquitto_pub -q 1 -t fx3u/$ST/cmd/fw -m install; echo 'install requested'; fi
if [ $WATCH -gt 0 ]; then timeout $WATCH mosquitto_sub -v -t fx3u/$ST/log -t fx3u/$ST/fw/state -t fx3u/$ST/status || true; fi"
echo "$SEQ" > "$SEQF"
chmod 600 "$SEQF"
echo "release seq $SEQ for $ST published ($URL)"
