#!/usr/bin/env bash
# Layer: target build (no flashing). ESP-IDF v5.5.5, esp32c6.
#   scripts/build.sh            # default build (TX and write OFF) -> build/
#   scripts/build.sh writecheck # compile-only check of the write variant -> build-writecheck/ (never flashed)
#   scripts/build.sh tx         # owner GO 2026-12-02: TX wired, reads + 115200 + clock mailbox, NO program
#                               # write (WRITE_ENABLE=n) -> build-tx/ (flash.sh --tx)
#   scripts/build.sh proto      # ESP-NOW prototype for boards WITHOUT a PLC: TX and write OFF, PLC model
#                               # -> build-proto/ (flash.sh --proto)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IDF_VERSION=v5.5.5
# shellcheck disable=SC1090
if [[ -n "${IDF_PATH:-}" ]] && command -v idf.py >/dev/null; then
  # IDF already active (export.sh of any installation): only the version is checked.
  v="$(idf.py --version 2>/dev/null)" && [[ "$(tail -1 <<<"$v")" == "ESP-IDF ${IDF_VERSION}" ]] \
    || { echo "need ESP-IDF ${IDF_VERSION} (active: ${v:-idf.py error})"; exit 1; }
else
# EIM install: activate_idf_*.sh refuses non-interactive sourcing ($0 check), but prints its
# environment with -e. Export exactly those variables (PATH includes the IDF python venv).
ORIG_PATH="$PATH"
while IFS='=' read -r k v; do
  case "$k" in PATH|IDF_*|ESP_*|OPENOCD_SCRIPTS) export "$k=$v" ;; esac
done < <(bash "$HOME/.espressif/tools/activate_idf_${IDF_VERSION}.sh" -e)
export PATH="$IDF_PYTHON_ENV_PATH/bin:$IDF_PATH/tools:$PATH:$ORIG_PATH"
[[ "${ESP_IDF_VERSION:-}" == 5.5 && "$IDF_PATH" == */${IDF_VERSION}/esp-idf ]] || { echo "need ESP-IDF ${IDF_VERSION}"; exit 1; }
v="$(idf.py --version 2>/dev/null)" && [[ "$(tail -1 <<<"$v")" == "ESP-IDF ${IDF_VERSION}" ]] \
  || { echo "need ESP-IDF ${IDF_VERSION} (EIM: ${v:-idf.py error})"; exit 1; }
fi
cd "$HERE"
[[ -s keys/release_pub.bin ]] || { echo "keys/release_pub.bin missing: python3 tools/fx_release.py keygen"; exit 1; }
if [[ "${1:-}" == writecheck ]]; then
  printf 'CONFIG_FX3U_TX_WIRED=y\nCONFIG_FX3U_WRITE_ENABLE=%s\nCONFIG_FX3U_BAUD_SWITCH=y\nCONFIG_FX3U_CLOCK_SET=y\n' > build-writecheck.defaults
  idf.py -B build-writecheck -D SDKCONFIG=build-writecheck/sdkconfig \
         -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;build-writecheck.defaults" build
  echo "writecheck: compiled only; flash.sh refuses this directory"
  exit 0
fi
touch main/CMakeLists.txt  # re-run configure so FX_BUILD_ID (commit + time) is fresh for every build
# sdkconfig.defaults apply only to keys missing from an existing sdkconfig: start every build from
# the defaults, so a new default (e.g. D27 CONFIG_UART_ISR_IN_IRAM) is never silently ignored.
case "${1:-}" in tx) rm -f build-tx/sdkconfig ;; proto) rm -f build-proto/sdkconfig ;; *) rm -f build/sdkconfig ;; esac
if [[ "${1:-}" == tx ]]; then
  BD=build-tx
  printf 'CONFIG_FX3U_TX_WIRED=y\nCONFIG_FX3U_WRITE_ENABLE=%s\nCONFIG_FX3U_BAUD_SWITCH=y\nCONFIG_FX3U_CLOCK_SET=y\nCONFIG_FX3U_MAILBOX=y\n' "${FX3U_TX_WRITE:-y}" > build-tx.defaults
  idf.py -B "$BD" -D SDKCONFIG="$BD/sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;build-tx.defaults" build
  grep -q '^CONFIG_FX3U_TX_WIRED=y' "$BD/sdkconfig" || { echo "REFUSED: tx build without TX"; exit 1; }
  # owner 2026-12-02: the node may deploy signed program releases (rule "never WRITE on a board" lifted)
  # FX3U_TX_WRITE=n: one-off bridge image (no WRITE, accepts a WRITE image over OTA)
  [[ "${FX3U_TX_WRITE:-y}" == n ]] || grep -q '^CONFIG_FX3U_WRITE_ENABLE=y' "$BD/sdkconfig" || { echo "REFUSED: tx build without WRITE"; exit 1; }
  grep -q '^CONFIG_UART_ISR_IN_IRAM=y' "$BD/sdkconfig" || { echo "REFUSED: tx build without UART ISR in IRAM (D27)"; exit 1; }
  PATS=()  # owner 2026-12-02: program write, STOP and RUN frames allowed (signed releases, fxdeploy)
else
  BD=build
  if [[ "${1:-}" == proto ]]; then
    BD=build-proto
    printf 'CONFIG_FX3U_TX_WIRED=n\nCONFIG_FX3U_WRITE_ENABLE=n\nCONFIG_FX3U_PROTO=y\n' > build-proto.defaults
    idf.py -B "$BD" -D SDKCONFIG="$BD/sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;build-proto.defaults" build
  else
    idf.py -B "$BD" -D SDKCONFIG="$BD/sdkconfig" build
  fi
  # the image for the board must have TX and write disabled.
  if grep -Eq '^CONFIG_FX3U_(TX_WIRED|WRITE_ENABLE)=y' "$BD/sdkconfig"; then
    echo "REFUSED: default build has TX or write enabled"; exit 1
  fi
  # D23/D26: no 115200 frame and no D word-write format in the default image.
  PATS=(E72560 E82560 'E1%05X' E100EEC04D02B0804 '1%04X%02X')
fi
# no write frames in the binary.
for s in "${PATS[@]+"${PATS[@]}"}"; do
  if grep -aq -- "$s" "$BD/fx3u_node.bin"; then echo "REFUSED: '$s' found in image"; exit 1; fi
done
# No secrets in the image (config lives in the fxcfg partition, not in the app).
if [[ -f provision/secrets.env ]]; then
  while IFS='=' read -r k v; do
    [[ -z "$v" || "$k" =~ ^# ]] && continue
    # mqtt_uri is not a secret: the TLS image carries the legacy broker URI on purpose (CONFIG_FX3U_MQTT_LEGACY_URI)
    [[ "$k" =~ ^(wifi_ssid|wifi_ssid2|wifi_ssid3|wifi_pass|wifi_pass2|wifi_pass3|mqtt_user|mqtt_pass|link_key)$ ]] || continue
    if grep -aqF -- "$v" "$BD/fx3u_node.bin"; then echo "REFUSED: value of $k found in image"; exit 1; fi
  done < provision/secrets.env
fi
( cd "$BD" && sha256sum fx3u_node.bin bootloader/bootloader.bin partition_table/partition-table.bin ota_data_initial.bin | tee SHA256SUMS )
python3 - "$BD" <<'PY' | tee "$BD/BUILD_ID"
import re, sys
m = re.search(r'FX_BUILD_ID=\\+"([^\\"]+)', open(sys.argv[1] + '/compile_commands.json').read())
print('build id:', m.group(1) if m else 'UNKNOWN')
PY
echo "build OK ($BD): $(grep -E '^CONFIG_FX3U_(TX_WIRED|WRITE_ENABLE|BAUD_SWITCH|CLOCK_SET)=' "$BD/sdkconfig" | tr '\n' ' ')"
