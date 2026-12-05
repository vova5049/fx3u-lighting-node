#!/usr/bin/env python3
"""PDF instrukcji: prywatny generator PDF autora, dane w docs/instrukcja/instrukcja.toml.

    python3 tools/build_instrukcja.py             # PL: docs/instrukcja/
    python3 tools/build_instrukcja.py --lang en   # EN: docs/manual/manual.toml (tłumaczenie)

Przed budową: każdy wiersz bloku kodu ma najwyżej MAX_CODE znaków. Dłuższy wiersz PDF zawija, a skopiowane
polecenie rozpada się wtedy na dwa. Długie polecenie dziel przez `\\`.
"""
import os
import re
import sys
from pathlib import Path

GEN = Path(os.environ.get('INSTRUKCJA_PDF_GEN') or sys.exit('Generator PDF nie jest częścią repo: ustaw INSTRUKCJA_PDF_GEN. Gotowy PDF jest w docs/instrukcja/.'))
ARGS = sys.argv[1:]
EN = ARGS[:2] == ['--lang', 'en']
if EN:
    ARGS = ARGS[2:]
CFG = Path(__file__).resolve().parents[1] / ('docs/manual/manual.toml' if EN else 'docs/instrukcja/instrukcja.toml')
MAX_CODE = 88
FENCE = re.compile(r'^([ ]*)```[\w-]*\n(.*?)^\1```', re.M | re.S)

long_lines = []
for md in sorted(CFG.parent.glob('0*.md')):
    for m in FENCE.finditer(md.read_text(encoding='utf-8')):
        for line in m.group(2).splitlines():
            if len(line) - len(m.group(1)) > MAX_CODE:
                long_lines.append(f'{md.name}: {line.strip()[:60]}…')
if long_lines:
    sys.exit('wiersz kodu > %d znaków (PDF go zawinie):\n  ' % MAX_CODE + '\n  '.join(long_lines))
os.execvp(sys.executable, [sys.executable, str(GEN), str(CFG)] + ARGS)
