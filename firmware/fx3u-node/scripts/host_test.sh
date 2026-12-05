#!/usr/bin/env bash
# Layer: host. fxcore + emulator with ASan/UBSan, manifest cross-check with tools/fx_release.py,
# differential test against the pinned Python Session.deploy. No hardware.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
OUT="$HERE/build-host"
mkdir -p "$OUT"
CORE="$HERE/components/fxcore"
SRC=("$CORE/fxproto.c" "$CORE/fxdeploy.c" "$CORE/fxmanifest.c" "$CORE/fxsniff.c" "$CORE/fxlinks.c" "$CORE/fxbridge.c" "$HERE/host/port_openssl.c"
     "$HERE/host/fxemu.c" "$HERE/host/scenario.c")
CFLAGS=(-std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations -g -O1 -I"$CORE/include" -I"$HERE/host"
        -DFX_CORE_WRITE_ALLOWED -DFX_CORE_BAUD_SWITCH -DFX_CORE_CLOCK_SET -DFX_CORE_MAILBOX -DFX_TEST_HEADER_DIGEST)

# 16K scenarios need the real static program header (private backups); skipped without it.
HDR="$REPO/hardware_backups/2026-11-14_plc2/baseline/header.bin"
if [[ -f "$HDR" ]]; then export FX_HEADER_BIN="$HDR"; fi

gcc "${CFLAGS[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "${SRC[@]}" "$HERE/host/test_core.c" "$HERE/host/test_manifest.c" "$HERE/host/test_ext.c" "$HERE/host/test_links.c" "$HERE/host/test_bridge.c" -lcrypto -o "$OUT/test_core"
gcc "${CFLAGS[@]}" -shared -fPIC "${SRC[@]}" -lcrypto -o "$OUT/libfxemu.so"

# Release fixture from the Python tool (throw-away key in the build dir).
python3 "$REPO/tools/fx_release.py" fixture --out "$OUT/fixture"
export FX_RELEASE_FIXTURE="$OUT/fixture"

# gcc 9 ASan + kernel 6.x high mmap entropy can loop on DEADLYSIGNAL: run without ASLR.
NOASLR=(setarch "$(uname -m)" -R)
"${NOASLR[@]}" "$OUT/test_core"
# Same core without FX_CORE_WRITE_ALLOWED (the flashed configuration): writes must be impossible.
gcc -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations -g -I"$CORE/include" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$CORE/fxproto.c" "$CORE/fxdeploy.c" "$HERE/host/port_openssl.c" "$HERE/host/test_nowrite.c" \
    -lcrypto -o "$OUT/test_nowrite"
"${NOASLR[@]}" "$OUT/test_nowrite"
# the flashed TX configuration (115200 + clock mailbox, no program write).
gcc -std=c11 -Wall -Wextra -Werror -Wno-deprecated-declarations -g -I"$CORE/include" \
    -DFX_CORE_BAUD_SWITCH -DFX_CORE_CLOCK_SET -DFX_CORE_MAILBOX -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$CORE/fxproto.c" "$CORE/fxdeploy.c" "$CORE/fxlinks.c" "$HERE/host/port_openssl.c" "$HERE/host/test_nowrite_tx.c" \
    -lcrypto -o "$OUT/test_nowrite_tx"
"${NOASLR[@]}" "$OUT/test_nowrite_tx"
# MQTT URI selection for the TLS-only image.
gcc -std=c11 -Wall -Wextra -Werror -g -I"$CORE/include" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$CORE/fxuri.c" "$HERE/host/test_uri.c" -o "$OUT/test_uri"
"${NOASLR[@]}" "$OUT/test_uri"
python3 "$HERE/host/diff_test.py" --lib "$OUT/libfxemu.so" --c-test "$OUT/test_core" --repo "$REPO"
