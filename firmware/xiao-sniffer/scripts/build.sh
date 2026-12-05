#!/usr/bin/env bash
# Layer: target build (no flashing). Reproducible compile with the pinned toolchain.
#   scripts/build.sh setup     # fetch arduino-cli + esp32 core into .deps/ (or set FX_DEPS to reuse one)
#   scripts/build.sh build     # -> build/fw/  (+ SHA-256 of the image)
# FX_DEPS: optional path to an existing deps dir with the SAME pinned versions
#          (e.g. ~/code/l47-track/tools/l47-supla-gateway/.deps) — avoids a 1.7 GB download.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "$HERE/versions.env"
DEPS="${FX_DEPS:-$HERE/.deps}"
CLI="$DEPS/bin/arduino-cli"
CFG="$HERE/build/arduino-cli.yaml"

writecfg() {
  mkdir -p "$HERE/build"
  cat > "$CFG" <<EOC
board_manager:
  additional_urls:
    - ${ESP32_INDEX_URL}
directories:
  data: $DEPS/arduino15
  downloads: $DEPS/arduino15/staging
  "user": $DEPS/sketchbook
EOC
}

setup() {
  mkdir -p "$DEPS/bin"
  if ! "$CLI" version 2>/dev/null | grep -q "Version: ${ARDUINO_CLI_VERSION} "; then
    curl -fsSL -o "$DEPS/acli.tgz" \
      "https://github.com/arduino/arduino-cli/releases/download/v${ARDUINO_CLI_VERSION}/arduino-cli_${ARDUINO_CLI_VERSION}_Linux_64bit.tar.gz"
    tar xzf "$DEPS/acli.tgz" -C "$DEPS/bin" arduino-cli && rm "$DEPS/acli.tgz"
  fi
  writecfg
  "$CLI" --config-file "$CFG" core update-index
  "$CLI" --config-file "$CFG" core install "esp32:esp32@${ESP32_CORE_VERSION}"
  rm -rf "$DEPS/arduino15/staging"
}

build() {
  writecfg
  "$CLI" version | grep -q "Version: ${ARDUINO_CLI_VERSION} " || { echo "arduino-cli != ${ARDUINO_CLI_VERSION}"; exit 2; }
  test -d "$DEPS/arduino15/packages/esp32/hardware/esp32/${ESP32_CORE_VERSION}" || { echo "esp32 core ${ESP32_CORE_VERSION} missing: run setup"; exit 2; }
  local sk="$HERE/xiao_sniffer" out="$HERE/build/fw" created=0
  if [ ! -f "$sk/secrets.h" ]; then
    cp "$sk/secrets.example.h" "$sk/secrets.h"; created=1
    trap "rm -f '$sk/secrets.h'" EXIT  # placeholder only for the compile check, removed even on failure
  fi
  local id
  id="$(git -C "$HERE" rev-parse --short=10 HEAD 2>/dev/null || echo nogit)$([ -z "$(git -C "$HERE" status --porcelain -- . 2>/dev/null)" ] || echo -dirty)-$(date -u +%Y%m%dT%H%MZ)"
  "$CLI" --config-file "$CFG" compile --fqbn "$FQBN" --output-dir "$out" \
    --build-property "compiler.cpp.extra_flags=-DFX_BUILD_ID=\"$id\"" --warnings default "$sk"
  echo "build_id=$id"
  sha256sum "$out"/xiao_sniffer.ino.bin | tee "$out/SHA256SUMS"
}

case "${1:-build}" in setup) setup ;; build) build ;; *) echo "usage: $0 setup|build"; exit 1 ;; esac
