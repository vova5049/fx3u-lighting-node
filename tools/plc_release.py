#!/usr/bin/env python3
"""Wydanie programu PLC z CSV generatora: różnice wobec PLC, token, podpis, publikacja. Bez GX.

  python3 tools/plc_release.py diff A B [-U 3]                # A, B: .csv | .bin; kod 0 równe, 1 różne, 2 błąd
  python3 tools/plc_release.py diff A --station plc1          # A vs OSTATNI skrót zgłoszony przez węzeł (MQTT, odczyt)
  python3 tools/plc_release.py release ŹRÓDŁO --station plc1   # krok 1: różnice + token
  python3 tools/plc_release.py release ŹRÓDŁO --station plc1 --approve TOKEN [--publish]   # krok 2: podpis
  python3 tools/plc_release.py seq --station plc1              # rezerwacja numeru dla ręcznego fx_release (awaria)

ŹRÓDŁO: CSV w formacie eksportu GX (`stations/out/PLCn.csv`). Projekty GX Works2 (`.gxw`) obsługuje opcjonalna
wtyczka `gxw_tool.py`, której nie ma w publicznym repo. Narzędzie nigdy nie wysyła `cmd/install`.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import NamedTuple

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from plcrel import ReleaseError  # noqa: E402


class Instr(NamedTuple):
    mnemonic: str
    operands: list[str]
    offset: int = 0


def _gxw():
    """Prywatna wtyczka `.gxw` (gxw_tool); w publicznym repo jej nie ma."""
    try:
        import gxw_tool
    except ImportError:
        raise ReleaseError('obsługa projektów .gxw nie jest częścią tego repo; użyj CSV') from None
    return gxw_tool


def select_copy(copies, choice):
    return _gxw().select_copy(copies, choice)


HEADER = ('Step No.', 'Line Statement', 'Instruction', 'I/O(Device)', 'Blank', 'PI Statement', 'Note')


def steps(instrs: list[Instr]) -> list[int]:
    """Numery kroków z mapy kompilatora (wheel), tak jak sprawdza je compile-csv."""
    sys.path.insert(0, str(HERE))
    import toolkit_wheel
    toolkit_wheel.activate()
    from fx3u.bytecode import Instruction
    from fx3u.experimental_codec import assemble
    try:
        _, mapping = assemble([Instruction(i.mnemonic, tuple(i.operands)) for i in instrs])
    except ValueError as e:
        raise ReleaseError(f'kompilator odrzucił program: {e}') from None
    if len(mapping) != len(instrs):
        raise ReleaseError('mapa kroków kompilatora ma inną liczbę instrukcji')
    return [m['step'] for m in mapping]


def to_csv_text(instrs: list[Instr], title: str) -> str:
    buf = io.StringIO()
    w = csv.writer(buf, delimiter='\t', quotechar='"', quoting=csv.QUOTE_ALL, lineterminator='\r\n')
    w.writerow([title])
    w.writerow(['PLC Information:', 'FXCPU FX3U/FX3UC'])
    w.writerow(HEADER)
    for st, ins in zip(steps(instrs), instrs):
        ops = ins.operands or ['']
        w.writerow([str(st), '', ins.mnemonic, ops[0], '', '', ''])
        for op in ops[1:]:
            w.writerow(['', '', '', op, '', '', ''])
    return buf.getvalue()


STATIONS = {'plc1': 'stations/out/PLC1.csv', 'plc2': 'stations/out/PLC2.csv'}


REPO = HERE.parent


MQTT_ENV = Path.home() / '.config/fx3u-node/mqtt-broker-host.env'


def _compile_csv_file(csv_path: Path) -> bytes:
    """compile-csv --experimental w katalogu tymczasowym; nic nie zapisuje obok wejścia."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'p.bin'
        r = subprocess.run([sys.executable, str(HERE / 'fx_cli.py'), 'compile-csv', '--experimental',
                            str(csv_path), str(out)], capture_output=True, text=True)
        if r.returncode != 0 or not out.exists():
            raise ReleaseError(f'kompilacja {csv_path} nie powiodła się: {(r.stderr or r.stdout).strip()[-300:]}')
        return out.read_bytes()


def program_image(path: str, copy: int | None) -> bytes:
    p = Path(path)
    if not p.is_file():
        raise ReleaseError(f'brak pliku {path}')
    suf = p.suffix.lower()
    if suf == '.bin':
        if copy is not None:
            raise ReleaseError('--copy dotyczy tylko .gxw')
        try:
            return p.read_bytes()
        except OSError as e:
            raise ReleaseError(f'nie można odczytać {path}: {e}') from None
    if suf == '.csv':
        if copy is not None:
            raise ReleaseError('--copy dotyczy tylko .gxw')
        return _compile_csv_file(p)
    if suf == '.gxw':
        g = _gxw()
        c = g.select_copy(g.load(path), copy)
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 'p.csv'
            f.write_bytes(to_csv_text(c.instrs, p.stem).encode('utf-16'))
            return _compile_csv_file(f)
    raise ReleaseError(f'nieznany typ pliku {path} (oczekiwano .gxw, .csv albo .bin)')


def _mqtt_client():
    import fxmqtt as gm
    return gm.client()


def _mqtt_creds() -> tuple[str, str]:
    """Plik .env czytany jako dane (bez `source`). Błąd nie zawiera wartości z pliku."""
    import fxmqtt as gm
    return gm.creds(MQTT_ENV)


def check_state(station: str, status_raw: bytes, state_raw: bytes) -> dict:
    status = status_raw.decode('utf-8', 'replace').strip()
    if status != 'online':
        raise ReleaseError(f'węzeł {station} nie jest online (status={status!r}); skrót może być nieaktualny')
    try:
        state = json.loads(state_raw)
    except ValueError:
        raise ReleaseError('stan programu z MQTT to nie JSON') from None
    if not isinstance(state, dict):
        raise ReleaseError('stan programu z MQTT ma zły format')
    if state.get('in_progress') is not False:
        raise ReleaseError(f'węzeł {station}: instalacja w toku albo stan nieznany (in_progress={state.get("in_progress")!r})')
    return state


def fetch_installed(station: str, timeout: float = 10.0, client_factory=_mqtt_client, creds=_mqtt_creds) -> dict:
    """Retained `fx3u/<st>/update/state` i `fx3u/<st>/status`. Tylko subskrypcja.
    Wymaga: status = online, stan JSON z `installed_version`, `in_progress` = false. Inaczej ReleaseError."""
    import fxmqtt as gm
    ts, tst = f'fx3u/{station}/update/state', f'fx3u/{station}/status'
    got = gm.get([ts, tst], timeout, client_factory=client_factory, creds_fn=creds)
    return check_state(station, got[tst], got[ts])


def _windows() -> list[int]:
    sys.path.insert(0, str(HERE))
    from fx_release import LAYOUTS
    return sorted({size for _, size in LAYOUTS.values()}, reverse=True)


def match_window(program: bytes, inst: str) -> int | None:
    """Okno (B), dla którego sha256(program + 0xFF)[:12] = inst; None, gdy żadne."""
    from plcrel.diff import window_sha
    for size in _windows():
        if len(program) <= size and window_sha(program, size)[:12] == inst:
            return size
    return None


def _print_diff(la, lb, name_a, name_b, context) -> int:
    from plcrel.diff import unified
    equal, lines, summary = unified(la, lb, name_a, name_b, context)
    print('\n'.join(lines))
    print(json.dumps(summary, ensure_ascii=False))
    return 0 if equal else 1


def cmd_diff(a, fetch=fetch_installed) -> int:
    from plcrel.diff import listing, window_sha
    la = listing(program_image(a.a, a.copy_a))
    if a.station is None:
        if a.b is None:
            raise ReleaseError('podaj B albo --station')
        lb = listing(program_image(a.b, a.copy_b))
        return _print_diff(la, lb, a.a, a.b, a.context)
    if a.b is not None or a.copy_b is not None:
        raise ReleaseError('--station zamiast B, nie razem z B')
    if a.station not in STATIONS:
        raise ReleaseError(f'nieznana stacja {a.station!r} (znane: {sorted(STATIONS)})')
    state = fetch(a.station)
    inst = state.get('installed_version')
    if not isinstance(inst, str) or len(inst) != 12 or any(ch not in '0123456789abcdef' for ch in inst):
        raise ReleaseError(f'węzeł nie zna programu w PLC (installed_version={inst!r})')
    win = match_window(la.program, inst)
    print(f'Skrót zgłoszony przez węzeł {a.station}: {inst} (liczony przy pełnym odczycie programu: po instalacji, '
          f'przy starcie i co 24 h). Porównano okna {_windows()} B. To nie jest odczyt PLC teraz.', file=sys.stderr)
    result = {'station': a.station, 'reported_equal': win is not None, 'installed': inst, 'window': win,
              'reference': None}
    if win is not None:
        print(json.dumps(result))
        return 0
    from plcrel import release as gr
    ref, last_err = None, None
    for size in _windows():
        try:
            ref, _ = gr.find_reference(a.station, inst, size)
            break
        except ReleaseError as e:
            last_err = e
    if ref is None:
        print(f'UWAGA: {last_err}; różnice instrukcji niedostępne', file=sys.stderr)
    if ref is not None:
        result['reference'] = ref.label
        if ref.kind == 'gxw' and Path(a.a).suffix.lower() == '.csv':
            print(f'UWAGA: PLC ma wydanie z .gxw ({ref.label}); wydanie z generatora by je cofnęło', file=sys.stderr)
        print(f'Program zgłoszony przez węzeł = {ref.label}. Różnice instrukcji:', file=sys.stderr)
        _print_diff(ref.lst, la, f'PLC {a.station} = {ref.label}', a.a, a.context)
    print(json.dumps(result))
    return 1


def _mq_get(topics):
    import fxmqtt as gm
    return gm.get(topics, 10.0, client_factory=_mqtt_client, creds_fn=_mqtt_creds)


def _mq_publish(topic, payload):
    import fxmqtt as gm
    gm.publish_retained(topic, payload, client_factory=_mqtt_client, creds_fn=_mqtt_creds)


def cmd_release(a, get=None, publish=None) -> int:
    from plcrel import release as gr
    get, publish = get or _mq_get, publish or _mq_publish
    p = gr.prepare(a, get, select_copy, to_csv_text, check_state)
    print('\n'.join(p.diff_lines))
    if p.contract_changed:
        print('UWAGA: zmienione instrukcje tabeli powiązań / okna węzła', file=sys.stderr)
    if p.ref.kind != p.src.kind or p.ambiguous:
        print(f'UWAGA: baza {p.ref.label}, nowe źródło {p.src.kind} — linie „-” to zmiany, które zostaną cofnięte',
              file=sys.stderr)
    block = gr.blockers(p)
    if block:
        raise ReleaseError('; '.join(block))
    new12 = hashlib.sha256(p.new_window).hexdigest()[:12]
    if a.approve is None:
        print(f'\nTOKEN {p.token}  (stacja {p.station}, baza {p.installed} → nowy {new12}, '
              f'układ {p.retained.layout}). Nic nie zostało podpisane.', file=sys.stderr)
        print(f'Po przeczytaniu różnic: release {a.source} --station {p.station} --approve {p.token} '
              '[te same flagi] [--publish]', file=sys.stderr)
        return 0
    if a.approve != p.token:
        raise ReleaseError(f'token {a.approve} ≠ {p.token}: źródło, PLC, retained albo flagi zmieniły się od kroku 1 — '
                       'zacznij od kroku 1')
    version = gr.check_version(a.version or f'{"gxw" if p.src.kind == "gxw" else "gen"}-{p.src.sha256[:8]}')
    key = Path(a.key) if a.key else gr.CFG_DIR / 'release-key.pem'
    seq, blob = gr.build(p, version, key)
    files = gr.record_files(p, seq, version, blob)
    work = gr.work_dir() / f'{p.station}-seq{seq}'
    gr.write_dir(work, {**files, 'release.bin': blob})
    print(f'Wydanie {p.station} seq {seq} wersja {version}: {work}/release.bin (nowy {new12})', file=sys.stderr)
    if not a.publish:
        print('Nieopublikowane (brak --publish). Rekord w repo powstaje dopiero po potwierdzeniu publikacji.',
              file=sys.stderr)
        print(json.dumps({'station': p.station, 'seq': seq, 'image': new12, 'published': False, 'work': str(work)}))
        return 0
    target = gr.rec_dir() / p.station / f'seq{seq}'
    try:
        confirmed = gr.publish_and_confirm(p, seq, blob, get, publish, check_state)
        gr.write_dir(target, files)
    except Exception as e:  # od tej chwili wydanie mogło już trafić na broker
        msg = str(e) if str(e).startswith('NIE INSTALUJ') else f'NIE INSTALUJ: {type(e).__name__}: {e}'
        raise ReleaseError(f'{msg}. Pliki robocze: {work}. Sprawdź retained i stan węzła; rekord w repo odtwórz '
                       'ręcznie z plików roboczych tylko gdy zgadzają się z retained.') from None
    print(f'Opublikowano i potwierdzone przez węzeł. Rekord: {target.relative_to(gr.REPO)}', file=sys.stderr)
    print(f'W HA: „Program FX3U {p.station}” → wersja do instalacji MUSI być {confirmed}. Inna = nie instaluj. '
          'Instalacja zatrzymuje PLC (STOP); po RUN przywróć strefy według y sprzed instalacji.', file=sys.stderr)
    print(json.dumps({'station': p.station, 'seq': seq, 'image': confirmed, 'published': True,
                      'record': str(target.relative_to(gr.REPO))}))
    return 0


def cmd_seq(a, get=None) -> int:
    """Rezerwacja numeru dla ręcznego `fx_release make` (droga awaryjna) — ta sama reguła co `release`."""
    from plcrel import release as gr
    if a.station not in gr.STATIONS:
        raise ReleaseError(f'nieznana stacja {a.station!r}')
    t = f'fx3u/{a.station}/program/release'
    ret = gr.parse_retained((get or _mq_get)([t])[t], a.station)
    seq = gr.next_seq(a.station, ret.seq)
    gr.reserve_seq(a.station, seq)
    print(seq)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('release')
    p.add_argument('source')
    p.add_argument('--station', required=True)
    p.add_argument('--copy', type=int, help='tylko .gxw (wtyczka prywatna)')
    p.add_argument('--override-source', action='store_true')
    p.add_argument('--allow-contract-change', action='store_true')
    p.add_argument('--approve')
    p.add_argument('--version')
    p.add_argument('--key')
    p.add_argument('--publish', action='store_true')
    p.add_argument('-U', '--context', type=int, default=3)
    p = sub.add_parser('seq')
    p.add_argument('--station', required=True)
    p = sub.add_parser('diff')
    p.add_argument('a')
    p.add_argument('b', nargs='?')
    p.add_argument('--station')
    p.add_argument('--copy-a', type=int)
    p.add_argument('--copy-b', type=int)
    p.add_argument('-U', '--context', type=int, default=3)
    a = ap.parse_args(argv)
    try:
        if a.cmd in ('release', 'seq'):
            if getattr(a, 'context', 0) < 0:
                raise ReleaseError('-U musi być >= 0')
            if a.cmd == 'release' and a.publish and a.approve is None:
                raise ReleaseError('--publish tylko w kroku 2 (z --approve)')
            try:
                return cmd_release(a) if a.cmd == 'release' else cmd_seq(a)
            except ReleaseError:
                raise
            except Exception as e:
                raise ReleaseError(f'{type(e).__name__}: {e}') from None
        if a.cmd == 'diff':
            if a.context < 0:
                raise ReleaseError('-U musi być >= 0')
            try:
                return cmd_diff(a)
            except ReleaseError:
                raise
            except Exception as e:  # kod 1 znaczy „różne” — każdy inny błąd musi dać 2
                raise ReleaseError(f'{type(e).__name__}: {e}') from None
        raise ReleaseError(f'nieznana komenda {a.cmd}')
    except ReleaseError as e:
        print(f'BŁĄD: {e}', file=sys.stderr)
        return 2



if __name__ == '__main__':
    raise SystemExit(main())
