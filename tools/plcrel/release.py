"""Wydanie programu PLC z CSV generatora (albo `.gxw` przez prywatną wtyczkę) — dwa kroki z tokenem zatwierdzenia.

Krok 1 liczy różnice względem programu zgłoszonego przez węzeł i token. Krok 2 liczy wszystko od nowa,
porównuje token, podpisuje (tools/fx_release.py) i — z `--publish` — publikuje retained, czeka na potwierdzenie
węzła (`latest_version` i `seq`) i dopiero wtedy zapisuje rekord w repo. Narzędzie nigdy nie wysyła `cmd/install`.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path

from . import ReleaseError as GxwError
from .diff import Listing, listing, unified, window_sha

TOOLS = Path(__file__).resolve().parent.parent
REPO = TOOLS.parent
CFG_DIR = Path.home() / '.config/fx3u-node'
STATIONS = {'plc1': 'stations/out/PLC1.csv', 'plc2': 'stations/out/PLC2.csv'}
KNOWN_USED: dict[str, int] = {}   # numery seq zużyte poza retained i rekordami (np. wydania powrotne)
LAYOUT_BY_BYTE = {1: 'legacy_6096', 2: 'observed_16k'}
VERSION_RE = re.compile(r'[A-Za-z0-9._-]{1,32}')
TOKEN_TAG = b'gxw-release-v2'


def rec_dir() -> Path:
    return REPO / 'stations/releases'


def work_dir() -> Path:
    return CFG_DIR / 'releases'


def _fx_release():
    sys.path.insert(0, str(TOOLS))
    import fx_release
    return fx_release


# ------------------------------------------------------------------ retained wydanie
@dataclass
class Retained:
    raw: bytes
    station: str
    layout: str
    size: int
    seq: int

    @property
    def sha(self) -> str:
        return hashlib.sha256(self.raw).hexdigest()


def parse_retained(raw: bytes, station: str) -> Retained:
    """Nagłówek FXN1 retained wydania (bez sprawdzania podpisu — robi to węzeł). Zły nagłówek = błąd."""
    if len(raw) < 128 or raw[:4] != b'FXN1':
        raise GxwError(f'retained fx3u/{station}/program/release nie jest wydaniem FXN1')
    st = raw[4:20].rstrip(b'\0').decode('ascii', 'replace')
    if st != station:
        raise GxwError(f'retained wydanie jest dla stacji {st!r}, nie {station!r}')
    name = LAYOUT_BY_BYTE.get(raw[20])
    if name is None:
        raise GxwError(f'nieznany układ {raw[20]} w retained wydaniu')
    seq, size = struct.unpack_from('<II', raw, 24)
    if size != _fx_release().LAYOUTS[name][1]:
        raise GxwError(f'rozmiar {size} niezgodny z układem {name}')
    if len(raw) != 128 + 64 + size:
        raise GxwError(f'retained wydanie ma {len(raw)} B, oczekiwano {128 + 64 + size} B')
    return Retained(raw, st, name, size, seq)


# ------------------------------------------------------------------ źródło (jeden odczyt)
@dataclass
class Source:
    kind: str            # 'gxw' | 'generator'
    path: str
    sha256: str          # pliku źródłowego, z tego samego odczytu
    csv: bytes           # program jako CSV (UTF-16 dla .gxw; bajty pliku dla CSV generatora)
    lst: Listing
    copy: int | None = None


def compile_csv_bytes(csv: bytes) -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        src, out = Path(tmp) / 'p.csv', Path(tmp) / 'p.bin'
        src.write_bytes(csv)
        r = subprocess.run([sys.executable, str(TOOLS / 'fx_cli.py'), 'compile-csv', '--experimental',
                            str(src), str(out)], capture_output=True, text=True)
        if r.returncode != 0 or not out.exists():
            raise GxwError(f'kompilacja nie powiodła się: {(r.stderr or r.stdout).strip()[-300:]}')
        return out.read_bytes()


def load_source(path: str, copy: int | None, select_copy, to_csv_text) -> Source:
    p = Path(path)
    try:
        data = p.read_bytes()
    except OSError as e:
        raise GxwError(f'nie można odczytać {path}: {e}') from None
    sha = hashlib.sha256(data).hexdigest()
    suf = p.suffix.lower()
    if suf == '.gxw':
        try:  # prywatna wtyczka formatu GX Works2; w publicznym repo jej nie ma
            from gxw import Table, find_programs, hdb_streams_bytes
        except ImportError:
            raise GxwError('obsługa projektów .gxw nie jest częścią tego repo; użyj CSV') from None
        c = select_copy(find_programs(hdb_streams_bytes(data), Table.load()), copy)
        csv = to_csv_text(c.instrs, p.stem).encode('utf-16')
        return Source('gxw', path, sha, csv, listing(compile_csv_bytes(csv)), copy)
    if suf == '.csv':
        if copy is not None:
            raise GxwError('--copy dotyczy tylko .gxw')
        return Source('generator', path, sha, data, listing(compile_csv_bytes(data)))
    raise GxwError(f'źródło wydania musi być .gxw albo .csv, nie {path}')


# ------------------------------------------------------------------ baza = program zgłoszony przez węzeł
def git_rev(path: Path) -> str:
    """Rewizja git pliku i znacznik lokalnych zmian (pochodzenie wzorca w raporcie)."""
    try:
        r = subprocess.run(['git', 'log', '-1', '--format=%h %cs', '--', str(path)], capture_output=True,
                           text=True, cwd=path.parent)
        d = subprocess.run(['git', 'status', '--porcelain', '--', str(path)], capture_output=True, text=True,
                           cwd=path.parent)
    except OSError:
        return 'git niedostępny'
    return (r.stdout.strip() or 'poza git') + (' + lokalne zmiany' if d.stdout.strip() else '')


@dataclass
class Ref:
    kind: str
    label: str
    seq: int
    lst: Listing


def records(station: str) -> list[tuple[int, Path, dict]]:
    out = []
    d = rec_dir() / station
    if d.is_dir():
        for r in sorted(d.glob('seq*/release.json')):
            try:
                meta = json.loads(r.read_text())
                out.append((int(meta['seq']), r.parent, meta))
            except (OSError, ValueError, KeyError) as e:
                raise GxwError(f'uszkodzony rekord wydania {r}: {e}') from None
    return out


def find_reference(station: str, inst: str, size: int) -> tuple[Ref, bool]:
    """Wszystkie rekordy stacji i stations/out; tylko skrót okna `size` równy `inst`. Najnowszy `seq` wygrywa.
    Zwraca (baza, niejednoznaczne_pochodzenie)."""
    cands: list[Ref] = []
    for seq, d, meta in records(station):
        if meta.get('image_window_sha', '')[:12] == inst and meta.get('size') == size:
            lst = listing(compile_csv_bytes((d / 'program.csv').read_bytes()))
            if window_sha(lst.program, size)[:12] != inst:
                raise GxwError(f'rekord {d} nie odtwarza zapisanego skrótu')
            cands.append(Ref(meta['source_kind'], f'{d.relative_to(REPO)} ({meta["source_kind"]})', seq, lst))
    gen = REPO / STATIONS[station]
    if gen.is_file():
        lst = listing(compile_csv_bytes(gen.read_bytes()))
        if len(lst.program) <= size and window_sha(lst.program, size)[:12] == inst:
            cands.append(Ref('generator', f'{STATIONS[station]} (generator, {git_rev(gen)})', 0, lst))
    if not cands:
        raise GxwError(f'żaden rekord ani {STATIONS[station]} nie ma skrótu {inst} zgłoszonego przez węzeł — '
                       'bez wzorca nie ma listy różnic, więc nie ma wydania')
    best = max(cands, key=lambda r: r.seq)
    return best, len({c.kind for c in cands}) > 1


# ------------------------------------------------------------------ kontrakt tabeli powiązań i okna węzła
def contract_ranges() -> dict[str, set[int]]:
    sys.path.insert(0, str(REPO))
    from stations.config import TABLE, VSPACE
    d = set(range(VSPACE['d_status'], VSPACE['d_vreq'] + 8))                 # D24..D95 okno węzła
    d.add(int(str(VSPACE['d_epoch_latch']).lstrip('D')))                    # D200 epoka
    d |= set(range(TABLE['d_head'], TABLE['d_work'] + 26))                  # D202..D625 tabela, staging, suma
    lo, hi = VSPACE['m_req']
    m = set(range(lo, hi + 1))                                               # M300..M363 żądania
    m |= set(range(VSPACE['m_zone'], VSPACE['m_zone'] + 24))                 # stany stref 0..23
    m |= set(range(VSPACE['m_vreq'], VSPACE['m_vreq'] + 96))                 # M400..M495 lampki wirtualne
    m |= set(range(VSPACE['m_base'], VSPACE['m_base'] + VSPACE['n_stations'] * VSPACE['m_station']))
    m |= set(range(TABLE['m_pend'], TABLE['m_act'] + 16))                   # M1024..M1183 interpreter
    return {'D': d, 'M': m}


_OP = re.compile(r'^(?:K(\d+))?([A-Z])(\d+)$')
_BLOCK = re.compile(r'^D?(BMOV|FMOV|ZRST|BKCMP|BKADD|BKSUB|SFTL|SFTR|WSFL|WSFR)P?$')


def contract_rows(lst: Listing, ranges: dict[str, set[int]]) -> list[str]:
    """Instrukcje dotykające urządzeń kontraktu. Indeksowane (Z/V) i blokowe wchodzą zawsze, bo ich zasięg
    jest nieznany statycznie."""
    out = []
    for _, text in lst.rows:
        mn, *ops = text.split()
        hit = bool(_BLOCK.match(mn))
        wide = 2 if mn.startswith('D') else 1   # 32-bit (DMOV D23 pisze też D24); DEC itp. — nadmiar ostrożności
        for op in ops:
            if re.search(r'[ZV]\d', op):
                hit = True
                continue
            m = _OP.match(op)
            if not m or m.group(2) not in ranges:
                continue
            start = int(m.group(3))
            span = 4 * int(m.group(1)) * wide if m.group(1) else (wide if m.group(2) == 'D' else 1)
            if any(start + k in ranges[m.group(2)] for k in range(span)):
                hit = True
        if hit:
            out.append(text)
    return out


# ------------------------------------------------------------------ token, seq, wersja
def token(station: str, layout: str, base_sha: str, new_sha: str, retained_sha: str, flags: dict) -> str:
    h = hashlib.sha256(TOKEN_TAG)
    for part in (station, layout, base_sha, new_sha, retained_sha, json.dumps(flags, sort_keys=True)):
        h.update(b'|' + part.encode())
    return h.hexdigest()[:12]


def seq_file(station: str) -> Path:
    return CFG_DIR / f'prog_seq-{station}'


def next_seq(station: str, retained_seq: int) -> int:
    f = seq_file(station)
    used = [KNOWN_USED.get(station, 0), retained_seq] + [s for s, _, _ in records(station)]
    if f.exists():
        try:
            used.append(int(f.read_text().strip()))
        except ValueError:
            raise GxwError(f'uszkodzony plik rezerwacji {f}') from None
    nxt = max(used) + 1
    if nxt > 0xFFFFFFFF:
        raise GxwError('seq poza zakresem uint32 — wydanie niemożliwe bez decyzji właściciela')
    return nxt


def reserve_seq(station: str, seq: int) -> None:
    """Zapis atomowy przed podpisem; numer nigdy nie wraca (luki są nieszkodliwe)."""
    f = seq_file(station)
    f.parent.mkdir(parents=True, exist_ok=True)
    tmp = f.with_name(f.name + '.tmp')
    tmp.write_text(f'{seq}\n')
    os.replace(tmp, f)


def check_version(v: str) -> str:
    if not VERSION_RE.fullmatch(v):
        raise GxwError('--version: tylko [A-Za-z0-9._-], 1..32 znaki (węzeł wstawia wersję do JSON bez escapowania)')
    return v


# ------------------------------------------------------------------ przygotowanie (krok 1 i 2 liczą to samo)
@dataclass
class Prepared:
    station: str
    retained: Retained
    installed: str
    src: Source
    ref: Ref
    ambiguous: bool
    diff_lines: list[str]
    contract_changed: bool
    flags: dict
    token: str
    new_window: bytes = field(repr=False)
    base_window: bytes = field(repr=False)


def prepare(a, get, select_copy, to_csv_text, check_state) -> Prepared:
    st = a.station
    if st not in STATIONS:
        raise GxwError(f'nieznana stacja {st!r} (znane: {sorted(STATIONS)})')
    t_state, t_status, t_rel = f'fx3u/{st}/update/state', f'fx3u/{st}/status', f'fx3u/{st}/program/release'
    got = get([t_state, t_status, t_rel])
    state = check_state(st, got[t_status], got[t_state])
    inst = state.get('installed_version')
    if not isinstance(inst, str) or not re.fullmatch(r'[0-9a-f]{12}', inst):
        raise GxwError(f'węzeł nie zna programu w PLC (installed_version={inst!r})')
    ret = parse_retained(got[t_rel], st)
    src = load_source(a.source, a.copy, select_copy, to_csv_text)
    if len(src.lst.program) > ret.size:
        raise GxwError(f'program ({len(src.lst.program)} B) większy niż okno {ret.size} B')
    ref, ambiguous = find_reference(st, inst, ret.size)
    if src.lst.program == ref.lst.program:
        raise GxwError(f'brak zmian: źródło = program zgłoszony przez węzeł ({ref.label})')
    new_window = src.lst.program + b'\xff' * (ret.size - len(src.lst.program))
    base_window = ref.lst.program + b'\xff' * (ret.size - len(ref.lst.program))
    try:
        _fx_release().check_image(new_window, ret.layout)
    except SystemExit as e:
        raise GxwError(f'fx_release odrzucił obraz: {e}') from None
    _, lines, _ = unified(ref.lst, src.lst, f'PLC {st} = {ref.label}', f'{src.path} ({src.kind})', a.context)
    ranges = contract_ranges()
    contract_changed = contract_rows(ref.lst, ranges) != contract_rows(src.lst, ranges)
    flags = {'override_source': bool(a.override_source), 'allow_contract_change': bool(a.allow_contract_change),
             'copy': a.copy}
    tok = token(st, ret.layout, hashlib.sha256(base_window).hexdigest(), hashlib.sha256(new_window).hexdigest(),
                ret.sha, flags)
    return Prepared(st, ret, inst, src, ref, ambiguous, lines, contract_changed, flags, tok, new_window, base_window)


def blockers(p: Prepared) -> list[str]:
    out = []
    if (p.ambiguous or p.ref.kind != p.src.kind) and not p.flags['override_source']:
        why = 'pochodzenie bazy niejednoznaczne' if p.ambiguous else f'baza z {p.ref.kind}, nowe źródło {p.src.kind}'
        out.append(f'{why}: wydanie COFNIE zmiany drugiego źródła widoczne w różnicach — wymaga --override-source')
    if p.contract_changed and not p.flags['allow_contract_change']:
        out.append('zmienione instrukcje tabeli powiązań / okna węzła (stations/config.py) — przyciski z panelu '
                   '„Powiązania” mogą przestać działać; wymaga --allow-contract-change')
    return out


# ------------------------------------------------------------------ krok 2
def build(p: Prepared, version: str, key: Path) -> tuple[int, bytes]:
    fr = _fx_release()
    seq = next_seq(p.station, p.retained.seq)
    reserve_seq(p.station, seq)
    try:
        blob = fr.build_release(key, p.station, p.retained.layout, seq, version, p.base_window, p.new_window)
    except (SystemExit, ValueError, subprocess.CalledProcessError) as e:
        raise GxwError(f'podpis wydania nie powiódł się: {e}') from None
    if not fr.verify(fr.public_raw(key), blob[:fr.HEADER_LEN], blob[fr.HEADER_LEN:fr.HEADER_LEN + fr.SIG_LEN]):
        raise GxwError('samokontrola podpisu nie powiodła się')
    return seq, blob


def record_files(p: Prepared, seq: int, version: str, blob: bytes) -> dict[str, bytes]:
    meta = {'station': p.station, 'seq': seq, 'layout': p.retained.layout, 'size': p.retained.size,
            'version': version, 'source_kind': p.src.kind, 'source_path': p.src.path,
            'source_sha256': p.src.sha256, 'copy': p.src.copy,
            'base_reference': p.ref.label, 'base_window_sha': hashlib.sha256(p.base_window).hexdigest(),
            'image_window_sha': hashlib.sha256(p.new_window).hexdigest(),
            'release_sha256': hashlib.sha256(blob).hexdigest(), 'retained_before_sha': p.retained.sha,
            'token': p.token, 'flags': p.flags, 'created': time.strftime('%Y-%m-%dT%H:%M:%S%z')}
    return {'release.json': (json.dumps(meta, ensure_ascii=False, indent=1) + '\n').encode(),
            'program.csv': p.src.csv, 'changes.diff': ('\n'.join(p.diff_lines) + '\n').encode()}


def write_dir(target: Path, files: dict[str, bytes]) -> None:
    """Katalog powstaje w całości albo wcale (tmp obok + os.replace). Istniejący = błąd."""
    if target.exists():
        raise GxwError(f'{target} już istnieje')
    target.parent.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(dir=target.parent, prefix='.tmp-'))
    try:
        for name, data in files.items():
            (tmp / name).write_bytes(data)
        os.replace(tmp, target)
    except OSError as e:
        shutil.rmtree(tmp, ignore_errors=True)
        raise GxwError(f'zapis {target} nie powiódł się: {e}') from None


def publish_and_confirm(p: Prepared, seq: int, blob: bytes, get, publish, check_state, wait: float = 60.0) -> str:
    """Tuż przed publikacją: węzeł online, bez instalacji w toku, ta sama baza, ten sam retained co w kroku 1.
    Potem publikacja, odczyt zwrotny i potwierdzenie węzła (`latest_version` + `(seq N)`)."""
    st = p.station
    t_rel, t_state, t_status = f'fx3u/{st}/program/release', f'fx3u/{st}/update/state', f'fx3u/{st}/status'
    got = get([t_rel, t_state, t_status])
    state = check_state(st, got[t_status], got[t_state])
    if state.get('installed_version') != p.installed:
        raise GxwError(f'program w PLC zmienił się od sprawdzenia ({state.get("installed_version")} ≠ {p.installed}) '
                       '— nie publikuję')
    if hashlib.sha256(got[t_rel]).hexdigest() != p.retained.sha:
        raise GxwError('retained wydanie zmieniło się od kroku 1 — nie publikuję (ktoś inny publikował?)')
    publish(t_rel, blob)
    back = get([t_rel])[t_rel]
    if back != blob:
        raise GxwError('NIE INSTALUJ: odczyt zwrotny retained ≠ opublikowane wydanie')
    want = hashlib.sha256(p.new_window).hexdigest()[:12]
    end = time.time() + wait
    last = None
    while time.time() < end:
        try:
            last = json.loads(get([t_state])[t_state])
        except (ValueError, GxwError):
            last = None
        if (isinstance(last, dict) and last.get('latest_version') == want
                and f'(seq {seq})' in str(last.get('release_summary', ''))):
            return want
        time.sleep(2)
    raise GxwError(f'NIE INSTALUJ: węzeł nie zgłosił wydania {want} seq {seq} w {wait:.0f} s '
                   f'(ostatni stan: {str(last)[:200]}); retained zostaje, następne wydanie dostanie wyższy seq')
