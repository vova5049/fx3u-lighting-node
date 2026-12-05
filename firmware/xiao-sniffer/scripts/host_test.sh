#!/usr/bin/env bash
# Layer: host. Pure-C++ decoder tests, no Arduino, no hardware.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$HERE/build/host"
mkdir -p "$OUT"
g++ -std=c++17 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
  -o "$OUT/test_fxsniff" "$HERE/test/test_fxsniff.cpp"
# ASan under WSL can spin forever on DEADLYSIGNAL with ASLR on (observed): disable ASLR
# and bound the run, so a hang is a failure, not a stuck terminal.
timeout 60 setarch "$(uname -m)" -R "$OUT/test_fxsniff"
