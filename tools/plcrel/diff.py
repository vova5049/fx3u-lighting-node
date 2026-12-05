"""Porównanie dwóch programów FX3U w postaci kanonicznej: bajty → deasemblacja → instrukcje z krokami.

Postać kanoniczna usuwa różnice zapisu (X000/X0, wielkość liter), więc porównujemy sens, a nie tekst wejścia.
Ochrona przed fałszywym „równe”: wynik `equal` = równe BAJTY programu; równy tekst przy różnych bajtach jest
zgłaszany jako różnica. Każda instrukcja po deasemblacji musi zakodować się z powrotem do tych samych słów.
"""
from __future__ import annotations

import difflib
import hashlib
from dataclasses import dataclass

from . import ReleaseError as GxwError

WINDOW = 32000  # okno programu układu observed_16k (tools/fx_release.py LAYOUTS)


def _codec():
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    import toolkit_wheel
    toolkit_wheel.activate()
    from fx3u import experimental_codec
    return experimental_codec


@dataclass
class Listing:
    program: bytes            # bajty programu do END włącznie (bez dopełnienia)
    rows: list[tuple[int, str]]  # (krok, tekst instrukcji)

    @property
    def sha(self) -> str:
        return hashlib.sha256(self.program).hexdigest()

    @property
    def steps(self) -> int:
        return len(self.program) // 2


def window_sha(program: bytes, size: int = WINDOW) -> str:
    """SHA-256 okna programu tak jak liczy węzeł (program + 0xFF do rozmiaru okna)."""
    if len(program) > size:
        raise GxwError(f'program ({len(program)} B) większy niż okno {size} B')
    return hashlib.sha256(program + b'\xff' * (size - len(program))).hexdigest()


def listing(image: bytes) -> Listing:
    """Obraz (z dopełnieniem 0xFF albo bez) → instrukcje z krokami. Błąd przy braku END, obcych danych po END,
    nieznanym kodzie albo gdy instrukcja nie koduje się z powrotem do tych samych słów."""
    codec = _codec()
    if not image:
        raise GxwError('pusty obraz')
    try:
        instrs = codec.disassemble(image)
    except ValueError as e:
        raise GxwError(f'deasembler odrzucił obraz: {e}') from None
    rows, pos = [], 0
    for ins in instrs:
        try:
            code = codec.encode_instruction(ins)
        except ValueError as e:
            raise GxwError(f'krok {pos // 2}: {ins} nie koduje się z powrotem ({e})') from None
        if image[pos:pos + len(code)] != code:
            raise GxwError(f'krok {pos // 2}: {ins} koduje się inaczej niż w obrazie (postać niejednoznaczna)')
        rows.append((pos // 2, ' '.join([ins.mnemonic, *ins.operands])))
        pos += len(code)
    if not rows or rows[-1][1] != 'END':
        raise GxwError('brak END')
    return Listing(bytes(image[:pos]), rows)


def unified(a: Listing, b: Listing, name_a: str, name_b: str, context: int = 3) -> tuple[bool, list[str], dict]:
    """Zwraca (równe_bajty, wiersze wyniku, podsumowanie)."""
    ta, tb = [t for _, t in a.rows], [t for _, t in b.rows]
    summary = {'equal': a.program == b.program, 'sha_a': a.sha[:12], 'sha_b': b.sha[:12],
               'instr_a': len(ta), 'instr_b': len(tb), 'steps_a': a.steps, 'steps_b': b.steps,
               'removed': 0, 'added': 0}
    out = [f'--- {name_a} ({len(ta)} instr., {a.steps} kroków, sha {a.sha[:12]})',
           f'+++ {name_b} ({len(tb)} instr., {b.steps} kroków, sha {b.sha[:12]})']
    if summary['equal']:
        return True, out, summary
    sm = difflib.SequenceMatcher(a=ta, b=tb, autojunk=False)
    for group in sm.get_grouped_opcodes(context):
        i1, j1 = group[0][1], group[0][3]
        sa = a.rows[i1][0] if i1 < len(a.rows) else a.steps
        sb = b.rows[j1][0] if j1 < len(b.rows) else b.steps
        out.append(f'@@ krok {sa} / krok {sb} @@')
        for tag, x1, x2, y1, y2 in group:
            if tag == 'equal':
                out += [f'  {a.rows[k][0]:>5} {ta[k]}' for k in range(x1, x2)]
                continue
            out += [f'- {a.rows[k][0]:>5} {ta[k]}' for k in range(x1, x2)]
            out += [f'+ {b.rows[k][0]:>5} {tb[k]}' for k in range(y1, y2)]
            summary['removed'] += x2 - x1
            summary['added'] += y2 - y1
    if summary['removed'] == summary['added'] == 0:
        out.append('UWAGA: instrukcje mają ten sam tekst, ale bajty programu są różne')
    return False, out, summary
