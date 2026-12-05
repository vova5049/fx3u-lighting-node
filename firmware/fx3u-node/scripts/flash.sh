#!/usr/bin/env bash
# Layer: target. Flash the DEFAULT build (TX and write disabled) to the registered XIAO only.
#   scripts/flash.sh COM23 [--first]   # --first also erases nvs/fxcfg/fximg (0x9000..0x30000)
#   scripts/flash.sh COM23 --tx [--first]  # build-tx/ (TX wired, no program write); owner GO 2026-12-02
#   scripts/flash.sh COM4 --proto      # build-proto/ (no PLC) only to a board with role proto in boards.txt
# Uses the Windows esptool (py -3 -m esptool) because the board is attached to Windows.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${1:?usage: flash.sh COMn [--tx|--proto] [--first]}"
# flags in any order; unknown flags refused
MODE=""; WANT_FIRST=""
for a in "${@:2}"; do
  case "$a" in
    --tx|--proto) [[ -z "$MODE" ]] || { echo "only one of --tx/--proto"; exit 1; }; MODE="$a" ;;
    --first) WANT_FIRST=--first ;;
    *) echo "unknown argument: $a"; exit 1 ;;
  esac
done
set -- "$PORT" $MODE $WANT_FIRST
FIRST="${2:-}"
REG="$HERE/scripts/boards.txt"
[[ -f "$HERE/scripts/boards.txt" ]] || { echo "REFUSED: no scripts/boards.txt (copy scripts/boards.example.txt, add your boards)"; exit 1; }
ROLE=node
if [[ "$FIRST" == --proto ]]; then
  FIRST="${3:-}"
  ROLE=proto
  B="$HERE/build-proto"
  [[ -f "$B/sdkconfig" && -f "$B/flash_args" ]] || { echo "no build: run scripts/build.sh proto"; exit 1; }
  grep -q '^CONFIG_FX3U_PROTO=y' "$B/sdkconfig" || { echo "REFUSED: not a proto build"; exit 1; }
  if grep -Eq '^CONFIG_FX3U_(TX_WIRED|WRITE_ENABLE)=y' "$B/sdkconfig"; then echo "REFUSED: proto with TX/write"; exit 1; fi
  PATS=(E72560 E82560 'E1%05X' E100EEC04D02B0804 '1%04X%02X')
elif [[ "$FIRST" == --tx ]]; then
  FIRST="${3:-}"
  B="$HERE/build-tx"
  [[ -f "$B/sdkconfig" && -f "$B/flash_args" ]] || { echo "no build: run scripts/build.sh tx"; exit 1; }
  if ! grep -q '^CONFIG_FX3U_WRITE_ENABLE=y' "$B/sdkconfig"; then echo "REFUSED: tx build without WRITE (owner 2026-12-02)"; exit 1; fi
  PATS=()  # owner 2026-12-02: write frames allowed in the tx build
  echo "TX build: GPIO21 drives the PLC line (owner GO 2026-12-02)"
else
  B="$HERE/build"
  # refuse anything but the default configuration
  [[ -f "$B/sdkconfig" && -f "$B/flash_args" ]] || { echo "no build: run scripts/build.sh"; exit 1; }
  if grep -Eq '^CONFIG_FX3U_(TX_WIRED|WRITE_ENABLE)=y' "$B/sdkconfig"; then
    echo "REFUSED: build has TX or write enabled"; exit 1
  fi
  PATS=(E72560 E82560 'E1%05X' E100EEC04D02B0804 '1%04X%02X')
fi
for pat in "${PATS[@]}"; do  # the same patterns as build.sh
  if grep -aq -- "$pat" "$B/fx3u_node.bin"; then echo "REFUSED: '$pat' in image"; exit 1; fi
done
# flash only the files that build.sh checked
( cd "$B" && sha256sum --quiet -c SHA256SUMS ) || { echo "REFUSED: image differs from build.sh SHA256SUMS"; exit 1; }
ESPTOOL=(powershell.exe -NoProfile -Command py -3 -m esptool --chip esp32c6 --port "$PORT")
cd /mnt/c  # Windows tools need a Windows cwd
mac=$("${ESPTOOL[@]}" read-mac 2>&1 | tr -d '\r' | awk '/BASE MAC:/ {print $3; exit}')
if [[ "$ROLE" == proto ]]; then
  # a proto image never goes to the PLC node: only boards registered with role proto
  awk -v m="$mac" '$2==m && $3=="proto"{f=1} END{exit !f}' "$REG" || {
    echo "REFUSED: $PORT has BASE MAC '${mac:-?}', not a proto board in boards.txt"; exit 1; }
elif ! awk -v m="$mac" '$2==m && $3=="node"{f=1} END{exit !f}' "$REG"; then
  echo "REFUSED: $PORT has BASE MAC '${mac:-?}', not a node board in boards.txt"; exit 1
fi
echo "board identity OK: $mac ($(awk -v m="$mac" '$2==m{print $1}' "$REG"))"
if [[ "$FIRST" == --first ]]; then
  # this erases nvs (D17 marker, last_seq) and fximg. Only for a board that never had a write build.
  echo "WARNING: --first erases nvs/fxcfg/fximg (D17 marker and images, if any)"
  "${ESPTOOL[@]}" erase-region 0x9000 0x27000 2>&1 | tr -d '\r' | tail -2
fi
# flash_args: options line, then "offset path" lines relative to build/
args=()
while read -r off path; do
  [[ "$off" == 0x* ]] || continue
  args+=("$off" "$(wslpath -w "$B/$path")")
done < "$B/flash_args"
"${ESPTOOL[@]}" write-flash --flash-mode dio --flash-size 4MB --flash-freq 80m "${args[@]}" 2>&1 \
  | tr -d '\r' | tee "$B/flash.log" | grep -E "Wrote|Hash of data verified|Hard resetting|error|Error" || true
regions=$(grep -cE "^0x[0-9a-fA-F]+ " "$B/flash_args")
n=$(grep -c "Hash of data verified" "$B/flash.log" || true)
[[ "$n" -ge "$regions" ]] || { echo "FLASH FAILED (verified=$n of $regions)"; exit 1; }
echo "flash OK: $n regions verified; image $(sha256sum "$B/fx3u_node.bin" | cut -c1-16)"
