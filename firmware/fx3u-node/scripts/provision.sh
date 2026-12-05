#!/usr/bin/env bash
# Write the configuration (provision/secrets.env) into the fxcfg partition (0x10000, 0x6000).
#   scripts/provision.sh COM23 [provision/secrets-<station>.env]
# The board must be registered in scripts/boards.txt with the station= of the secrets file.
# Only the configuration partition is written; the application and the state NVS stay.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${1:?usage: provision.sh COMn [secrets file]}"
SECRETS="${2:-$HERE/provision/secrets.env}"
[[ -f "$SECRETS" ]] || { echo "missing $SECRETS (see secrets.env.example)"; exit 1; }
STATION=$(awk -F= '$1=="station"{print $2}' "$SECRETS")
[[ -f "$HERE/scripts/boards.txt" ]] || { echo "REFUSED: no scripts/boards.txt (copy scripts/boards.example.txt, add your boards)"; exit 1; }
EXPECTED_MAC=$(awk -v s="$STATION" '$1==s{print $2}' "$HERE/scripts/boards.txt")
[[ -n "$EXPECTED_MAC" ]] || { echo "REFUSED: station '$STATION' not in scripts/boards.txt"; exit 1; }
[[ -f "$SECRETS" ]] || { echo "missing $SECRETS (see secrets.env.example)"; exit 1; }
OUT="$HERE/provision/out"; mkdir -p "$OUT"; chmod 700 "$OUT"
CSV="$OUT/fxcfg.csv"
{
  echo "key,type,encoding,value"
  echo "fxnode,namespace,,"
  while IFS='=' read -r k v; do
    [[ -z "$k" || "$k" =~ ^# ]] && continue
    case "$k" in
      layout|x_count|y_count|clk_auto) echo "$k,data,u8,$v" ;;
      clk_d) [[ -n "$v" ]] && echo "$k,data,u8,$v" ;;   # empty = no clock mailbox (D26)
      baud) [[ -n "$v" ]] && echo "$k,data,u32,$v" ;;   # 9600 or 115200 (D23)
      mqtt_uri) [[ "$v" == *@* ]] && { echo "mqtt_uri must not contain user:pass@" >&2; exit 1; }
        echo "$k,data,string,$v" ;;
      link_key) [[ "$v" =~ ^[0-9a-f]{64}$ ]] || { echo "link_key: 64 hex chars" >&2; exit 1; }
        echo "$k,data,string,$v" ;;
      wifi_ssid|wifi_pass|wifi_ssid2|wifi_pass2|wifi_ssid3|wifi_pass3|mqtt_user|mqtt_pass|station|ntp|tz)
        [[ -n "$v" ]] && echo "$k,data,string,$v" ;;
      *) echo "unknown key $k" >&2; exit 1 ;;
    esac
  done < "$SECRETS"
} > "$CSV"
chmod 600 "$CSV"
"$HOME/.espressif/tools/python/v5.5.5/venv/bin/python" "$HOME/.espressif/v5.5.5/esp-idf/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py" \
  generate "$CSV" "$OUT/fxcfg.bin" 0x6000 >/dev/null
rm -f "$CSV"
ESPTOOL=(powershell.exe -NoProfile -Command py -3 -m esptool --chip esp32c6 --port "$PORT")
cd /mnt/c
mac=$("${ESPTOOL[@]}" read-mac 2>&1 | tr -d '\r' | awk '/BASE MAC:/ {print $3; exit}')
[[ "$mac" == "$EXPECTED_MAC" ]] || { echo "REFUSED: $PORT has BASE MAC '${mac:-?}'"; exit 1; }
"${ESPTOOL[@]}" write-flash 0x10000 "$(wslpath -w "$OUT/fxcfg.bin")" 2>&1 | tr -d '\r' | grep -E "Hash of data verified|rror"
rm -f "$OUT/fxcfg.bin"
echo "provisioned fxcfg (values not printed)"
