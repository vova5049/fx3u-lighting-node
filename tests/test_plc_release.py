"""Testy `plc_release release` / `seq` / `diff`. Bez sieci i bez PLC:
atrapa brokera z prostym modelem węzła, klucz tymczasowy, parser C węzła (`fxm_parse`) jako biblioteka."""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import plc_release as tool  # noqa: E402
from plc_release import Instr  # noqa: E402
from plcrel import ReleaseError as GxwError  # noqa: E402
from plcrel import release as gr  # noqa: E402
from plcrel.diff import window_sha  # noqa: E402

BASE_IL = ['LD X0', 'OUT Y0', 'LD M300', 'MOV K1 D621', 'END']
NEW_IL = ['LD X0', 'OUT Y1', 'LD M300', 'MOV K1 D621', 'END']


def csv_of(il: list[str]) -> bytes:
    ins = [Instr(l.split()[0], l.split()[1:], 0) for l in il]
    return tool.to_csv_text(ins, 'T').encode('utf-16')


def win(il: list[str], size=32000) -> bytes:
    p = gr.listing(gr.compile_csv_bytes(csv_of(il))).program
    return p + b'\xff' * (size - len(p))


class Node:
    """Broker z retained + model węzła: przyjmuje wydanie, gdy podpis i baza się zgadzają (jak D7/D8)."""

    def __init__(self, fr, pub, installed: bytes, station='plc1', seq=105, status=b'online', confirm=True):
        self.fr, self.pub, self.st, self.confirm = fr, pub, station, confirm
        self.installed = hashlib.sha256(installed).digest()
        self.retained = {f'fx3u/{station}/status': status}
        self.last_seq = seq
        self.publish(f'fx3u/{station}/program/release', self._blob(installed, installed, seq), initial=True)
        self.published = []

    def valid(self, blob) -> bool:
        """Jak węzeł: fxm_parse (podpis, rozmiar, stacja, sha obrazu, seq > last_seq) + układ 2."""
        out = ctypes.create_string_buffer(4096)
        rc = LIB.fxm_parse(ctypes.create_string_buffer(blob, len(blob)), ctypes.c_size_t(len(blob)),
                           ctypes.create_string_buffer(self.pub, 65), self.st.encode(),
                           ctypes.c_uint32(self.last_seq), out)
        return rc == 0 and blob[20] == 2

    def _blob(self, base, image, seq):
        return self.fr.build_release(self.key, self.st, 'observed_16k', seq, 'v8', base, image)

    def get(self, topics):
        missing = [t for t in topics if t not in self.retained]
        if missing:
            raise GxwError(f'brak {missing[0]}')
        return {t: self.retained[t] for t in topics}

    def publish(self, topic, blob, initial=False):
        if not initial:
            self.published.append((topic, blob))
        self.retained[topic] = blob
        img_sha = blob[64:96]
        base_ok = blob[32:64] == self.installed and self.valid(blob)
        inst12 = self.installed.hex()[:12]
        seq = struct.unpack_from('<I', blob, 24)[0]
        if base_ok and img_sha != self.installed and self.confirm:
            summary, latest = f'v (seq {seq}). Instalacja zatrzymuje PLC', img_sha.hex()[:12]
        else:
            summary, latest = 'wydanie: installed; ', inst12
        self.retained[f'fx3u/{self.st}/update/state'] = json.dumps(
            {'installed_version': inst12, 'latest_version': latest, 'in_progress': False,
             'release_summary': summary}).encode()


LIB = None


@pytest.fixture()
def env(tmp_path, monkeypatch):
    global LIB
    LIB = LIB or _c_parser()
    fr = gr._fx_release()
    key = tmp_path / 'k.pem'
    pub = fr.keygen(key, tmp_path / 'pub.bin')
    monkeypatch.setattr(gr, 'CFG_DIR', tmp_path / 'cfg')
    monkeypatch.setattr(gr, 'REPO', tmp_path / 'repo')
    out = tmp_path / 'repo/stations/out'
    out.mkdir(parents=True)
    (out / 'PLC1.csv').write_bytes(csv_of(BASE_IL))
    monkeypatch.setattr(gr, 'STATIONS', {'plc1': 'stations/out/PLC1.csv', 'plc2': 'stations/out/PLC2.csv'})
    monkeypatch.setattr(gr, 'KNOWN_USED', {'plc1': 106, 'plc2': 109})   # numery zużyte poza retained (model)
    Node.key = key
    node = Node(fr, pub, win(BASE_IL))
    src = tmp_path / 'new.csv'
    src.write_bytes(csv_of(NEW_IL))
    return {'fr': fr, 'key': key, 'pub': pub, 'node': node, 'src': src, 'tmp': tmp_path}


def args(src, **kw):
    a = dict(source=str(src), station='plc1', copy=None, override_source=False, allow_contract_change=False,
             approve=None, version=None, key=None, publish=False, context=1)
    a.update(kw)
    return argparse.Namespace(**a)


def run(e, capsys, **kw):
    kw.setdefault('key', str(e['key']))
    try:
        rc = tool.cmd_release(args(e['src'], **kw), get=e['node'].get, publish=e['node'].publish)
    except GxwError as err:
        return 2, capsys.readouterr(), str(err)
    return rc, capsys.readouterr(), ''


def step1_token(e, capsys, **kw) -> str:
    rc, out, err = run(e, capsys, **kw)
    assert rc == 0, err
    return out.err.split('TOKEN ')[1].split()[0]


# ------------------------------------------------------------------ jednostkowe
def test_token_changes_with_every_input():
    base = dict(station='plc1', layout='observed_16k', base_sha='a', new_sha='b', retained_sha='c',
                flags={'override_source': False})
    t0 = gr.token(**base)
    assert t0 == gr.token(**base)
    for k, v in (('station', 'plc2'), ('layout', 'legacy_6096'), ('base_sha', 'x'), ('new_sha', 'x'),
                 ('retained_sha', 'x'), ('flags', {'override_source': True})):
        assert gr.token(**{**base, k: v}) != t0


def test_version_rule():
    assert gr.check_version('gxw-1a2b.3_c') == 'gxw-1a2b.3_c'
    for bad in ('', 'a"b', 'zażółć', 'x' * 33, 'a b'):
        with pytest.raises(GxwError):
            gr.check_version(bad)


def test_next_seq_sources(env):
    assert gr.next_seq('plc1', 105) == 107                     # KNOWN_USED 106
    gr.reserve_seq('plc1', 120)
    assert gr.next_seq('plc1', 105) == 121
    assert gr.next_seq('plc1', 130) == 131
    gr.seq_file('plc1').write_text('zle')
    with pytest.raises(GxwError, match='rezerwacji'):
        gr.next_seq('plc1', 1)


def test_contract_rows_ranges_index_and_block():
    r = gr.contract_ranges()
    lst = gr.listing(gr.compile_csv_bytes(csv_of(
        ['LD X0', 'OUT Y0', 'MOV K1 D621', 'MOV K1 D700', 'LD M300', 'MOV K4M296 D0', 'MOV D0Z0 D1',
         'BMOV D0 D1 K2', 'END'])))
    rows = gr.contract_rows(lst, r)
    assert 'MOV K1 D621' in rows and 'LD M300' in rows and 'MOV K4M296 D0' in rows   # K4M296 sięga M300
    assert 'MOV D0Z0 D1' in rows and 'BMOV D0 D1 K2' in rows
    assert 'MOV K1 D700' not in rows and 'OUT Y0' not in rows


def test_parse_retained_rejects():
    with pytest.raises(GxwError, match='FXN1'):
        gr.parse_retained(b'XXXX' + b'\0' * 200, 'plc1')
    raw = bytearray(b'FXN1' + b'plc2'.ljust(16, b'\0') + bytes([2, 0, 0, 0]) + struct.pack('<II', 5, 32000))
    raw += b'\0' * (192 - len(raw))
    with pytest.raises(GxwError, match='stacji'):
        gr.parse_retained(bytes(raw), 'plc1')
    raw[4:20] = b'plc1'.ljust(16, b'\0')
    raw[20] = 9
    with pytest.raises(GxwError, match='układ'):
        gr.parse_retained(bytes(raw), 'plc1')


# ------------------------------------------------------------------ krok 1
def test_step1_shows_diff_and_token_no_side_effects(env, capsys):
    rc, out, err = run(env, capsys)
    assert rc == 0 and '- ' in out.out and 'OUT Y0' in out.out and '+ ' in out.out and 'OUT Y1' in out.out
    assert 'TOKEN' in out.err
    assert not gr.seq_file('plc1').exists() and not (env['tmp'] / 'cfg/releases').exists()
    assert env['node'].published == []


@pytest.mark.parametrize('change,match', [
    ('offline', 'nie jest online'),
    ('in_progress', 'w toku'),
    ('no_ref', 'bez wzorca'),
    ('same', 'brak zmian'),
    ('foreign', 'stacji'),
])
def test_step1_refusals(env, capsys, change, match):
    n = env['node']
    if change == 'offline':
        n.retained['fx3u/plc1/status'] = b'offline'
    elif change == 'in_progress':
        s = json.loads(n.retained['fx3u/plc1/update/state'])
        s['in_progress'] = True
        n.retained['fx3u/plc1/update/state'] = json.dumps(s).encode()
    elif change == 'no_ref':
        (gr.REPO / 'stations/out/PLC1.csv').write_bytes(csv_of(['LD X7', 'OUT Y7', 'END']))
    elif change == 'same':
        env['src'].write_bytes(csv_of(BASE_IL))
    elif change == 'foreign':
        blob = bytearray(n.retained['fx3u/plc1/program/release'])
        blob[4:20] = b'plc2'.ljust(16, b'\0')
        n.retained['fx3u/plc1/program/release'] = bytes(blob)
    rc, out, err = run(env, capsys)
    assert rc == 2 and match in err


def test_contract_change_needs_flag(env, capsys):
    env['src'].write_bytes(csv_of(['LD X0', 'OUT Y1', 'LD M300', 'END']))     # bez MOV K1 D621
    rc, out, err = run(env, capsys)
    assert rc == 2 and 'allow-contract-change' in err
    assert step1_token(env, capsys, allow_contract_change=True)


# ------------------------------------------------------------------ krok 2
def _c_parser():
    if not shutil.which('gcc'):
        pytest.skip('brak gcc')                 # brak kompilatora = pominięcie; błąd kompilacji = błąd testu
    core = ROOT / 'firmware/fx3u-node/components/fxcore'
    import tempfile
    so = Path(tempfile.mkdtemp()) / 'fxmanifest_test.so'
    r = subprocess.run(['gcc', '-std=c11', '-shared', '-fPIC', '-Wno-deprecated-declarations', f'-I{core}/include',
                        str(core / 'fxmanifest.c'), str(ROOT / 'firmware/fx3u-node/host/port_openssl.c'),
                        '-lcrypto', '-o', str(so)], capture_output=True, text=True)
    assert r.returncode == 0, f'kompilacja parsera C: {r.stderr[-400:]}'
    lib = ctypes.CDLL(str(so))
    lib.fxm_parse.restype = ctypes.c_int
    return lib


def test_step2_build_without_publish(env, capsys):
    tok = step1_token(env, capsys)
    rc, out, err = run(env, capsys, approve=tok)
    assert rc == 0, err
    res = json.loads(out.out.strip().splitlines()[-1])
    assert res == {'station': 'plc1', 'seq': 107, 'image': hashlib.sha256(win(NEW_IL)).hexdigest()[:12],
                   'published': False, 'work': res['work']}
    blob = (Path(res['work']) / 'release.bin').read_bytes()
    assert gr.seq_file('plc1').read_text().strip() == '107'
    assert env['node'].published == [] and not (gr.REPO / 'stations/releases').exists()
    # podpis, skróty, seq, układ: fx_release i parser C węzła
    fr = env['fr']
    assert fr.verify(env['pub'], blob[:128], blob[128:192])
    assert blob[32:64] == hashlib.sha256(win(BASE_IL)).digest() and blob[64:96] == hashlib.sha256(win(NEW_IL)).digest()
    lib = _c_parser()
    out_buf = ctypes.create_string_buffer(4096)
    buf, pub = ctypes.create_string_buffer(blob, len(blob)), ctypes.create_string_buffer(env['pub'], 65)
    assert lib.fxm_parse(buf, ctypes.c_size_t(len(blob)), pub, b'plc1', ctypes.c_uint32(105), out_buf) == 0
    assert lib.fxm_parse(buf, ctypes.c_size_t(len(blob)), pub, b'plc2', ctypes.c_uint32(105), out_buf) != 0
    assert lib.fxm_parse(buf, ctypes.c_size_t(len(blob)), pub, b'plc1', ctypes.c_uint32(107), out_buf) != 0


def test_step2_bad_or_stale_token(env, capsys):
    tok = step1_token(env, capsys)
    assert run(env, capsys, approve='000000000000')[0] == 2
    env['src'].write_bytes(csv_of(['LD X0', 'OUT Y2', 'LD M300', 'MOV K1 D621', 'END']))   # źródło zmienione
    rc, out, err = run(env, capsys, approve=tok)
    assert rc == 2 and 'zacznij od kroku 1' in err
    assert not gr.seq_file('plc1').exists()


def test_step2_flags_are_part_of_token(env, capsys):
    env['src'].write_bytes(csv_of(['LD X0', 'OUT Y1', 'LD M300', 'END']))
    tok = step1_token(env, capsys, allow_contract_change=True)
    rc, out, err = run(env, capsys, approve=tok)                 # bez flagi: najpierw blokada
    assert rc == 2 and 'allow-contract-change' in err


def test_step2_publish_confirm_and_record(env, capsys):
    tok = step1_token(env, capsys)
    rc, out, err = run(env, capsys, approve=tok, publish=True, version='test-1')
    assert rc == 0, err
    new12 = hashlib.sha256(win(NEW_IL)).hexdigest()[:12]
    assert f'MUSI być {new12}' in out.err
    rec = gr.REPO / 'stations/releases/plc1/seq107'
    meta = json.loads((rec / 'release.json').read_text())
    assert meta['seq'] == 107 and meta['image_window_sha'][:12] == new12 and meta['source_kind'] == 'generator'
    assert (rec / 'program.csv').read_bytes() == csv_of(NEW_IL) and not (rec / 'release.bin').exists()
    assert len(env['node'].published) == 1


def test_publish_refused_when_retained_changed(env, capsys, monkeypatch):
    tok = step1_token(env, capsys)
    n = env['node']
    real_get = n.get
    calls = {'n': 0}

    def get(topics):                         # między kroku 2 „prepare” a publikacją ktoś podmienia retained
        got = real_get(topics)
        if topics[0] == 'fx3u/plc1/program/release' and len(topics) == 3:   # kontrola tuż przed publikacją
            calls['n'] += 1
            if calls['n'] == 1:
                got = {**got, topics[0]: got[topics[0]] + b'x'}
        return got
    monkeypatch.setattr(n, 'get', get)
    rc, out, err = run(env, capsys, approve=tok, publish=True)
    assert rc == 2 and 'zmieniło się' in err and n.published == []
    assert not (gr.REPO / 'stations/releases').exists()


def test_publish_without_node_confirmation_says_do_not_install(env, capsys, monkeypatch):
    tok = step1_token(env, capsys)
    env['node'].confirm = False
    monkeypatch.setattr(gr.time, 'sleep', lambda s: None)
    real = gr.publish_and_confirm
    monkeypatch.setattr(gr, 'publish_and_confirm', lambda *a, **k: real(*a, **{**k, 'wait': 0.2}))
    rc, out, err = run(env, capsys, approve=tok, publish=True)
    assert rc == 2 and 'NIE INSTALUJ' in err
    assert not (gr.REPO / 'stations/releases').exists()


def test_record_becomes_reference_for_next_release(env, capsys):
    tok = step1_token(env, capsys)
    assert run(env, capsys, approve=tok, publish=True)[0] == 0
    # węzeł zainstalował seq 107
    n = env['node']
    n.installed = hashlib.sha256(win(NEW_IL)).digest()
    n.publish('fx3u/plc1/program/release', n.retained['fx3u/plc1/program/release'], initial=True)
    env['src'].write_bytes(csv_of(BASE_IL))                      # powrót do generatora
    rc, out, err = run(env, capsys)
    assert rc == 0, err
    assert 'stations/releases/plc1/seq107' in out.out
    tok2 = out.err.split('TOKEN ')[1].split()[0]
    rc, out, err = run(env, capsys, approve=tok2)
    assert json.loads(out.out.strip().splitlines()[-1])['seq'] == 108


def test_cli_publish_needs_approve_and_seq_command(env, capsys):
    assert tool.main(['release', str(env['src']), '--station', 'plc1', '--publish']) == 2
    assert tool.cmd_seq(argparse.Namespace(station='plc1'), get=env['node'].get) == 0
    assert capsys.readouterr().out.strip() == '107'
    assert tool.cmd_seq(argparse.Namespace(station='plc1'), get=env['node'].get) == 0
    assert capsys.readouterr().out.strip() == '108'


# ------------------------------------------------------------------ przypadki brzegowe
def test_contract_32bit_operand_reaches_into_range():
    r = gr.contract_ranges()
    lst = gr.listing(gr.compile_csv_bytes(csv_of(['LD X0', 'DMOV D0 D23', 'DMOV D0 D20', 'END'])))
    rows = gr.contract_rows(lst, r)
    assert 'DMOV D0 D23' in rows and 'DMOV D0 D20' not in rows


def test_seq_overflow_and_short_retained(env):
    with pytest.raises(GxwError, match='uint32'):
        gr.next_seq('plc1', 0xFFFFFFFF)
    raw = env['node'].retained['fx3u/plc1/program/release']
    with pytest.raises(GxwError, match='oczekiwano'):
        gr.parse_retained(raw[:128], 'plc1')


def test_publish_refused_when_plc_changed(env, capsys, monkeypatch):
    tok = step1_token(env, capsys)
    n = env['node']
    real_get = n.get

    def get(topics):
        got = real_get(topics)
        if topics[0] == 'fx3u/plc1/program/release' and len(topics) == 3:
            s = json.loads(got['fx3u/plc1/update/state'])
            s['installed_version'] = '0' * 12
            got = {**got, 'fx3u/plc1/update/state': json.dumps(s).encode()}
        return got
    monkeypatch.setattr(n, 'get', get)
    rc, out, err = run(env, capsys, approve=tok, publish=True)
    assert rc == 2 and 'zmienił się' in err and n.published == []


def test_record_write_failure_says_do_not_install(env, capsys, monkeypatch):
    tok = step1_token(env, capsys)
    real = gr.write_dir

    def failing(target, files):
        if 'stations/releases' in str(target):
            raise OSError('dysk pełny')
        return real(target, files)
    monkeypatch.setattr(gr, 'write_dir', failing)
    rc, out, err = run(env, capsys, approve=tok, publish=True)
    assert rc == 2 and err.startswith('NIE INSTALUJ') and 'Pliki robocze' in err


def test_node_model_rejects_replayed_seq(env):
    n = env['node']
    blob = n.fr.build_release(n.key, 'plc1', 'observed_16k', 105, 'v', win(BASE_IL), win(NEW_IL))
    assert not n.valid(blob)                      # seq 105 = last_seq → węzeł odrzuca
    blob = n.fr.build_release(n.key, 'plc1', 'observed_16k', 107, 'v', win(BASE_IL), win(NEW_IL))
    assert n.valid(blob)


def test_diff_station_finds_reference_in_6096_window(env, capsys, tmp_path):
    p = gr.listing(gr.compile_csv_bytes(csv_of(BASE_IL))).program
    inst = window_sha(p, 6096)[:12]
    f = tmp_path / 'a.csv'
    f.write_bytes(csv_of(NEW_IL))
    a = argparse.Namespace(a=str(f), b=None, station='plc1', copy_a=None, copy_b=None, context=1)
    rc = tool.cmd_diff(a, fetch=lambda st: {'installed_version': inst, 'in_progress': False})
    out = capsys.readouterr()
    assert rc == 1 and 'Różnice instrukcji' in out.err and 'OUT Y1' in out.out


def test_gxw_source_without_private_plugin_is_clear_error(env, capsys, monkeypatch, tmp_path):
    """Publiczne repo nie ma wtyczki .gxw: jasna odmowa, nie traceback."""
    monkeypatch.setitem(sys.modules, 'gxw', None)
    monkeypatch.setitem(sys.modules, 'gxw_tool', None)
    env['src'] = tmp_path / 'p.gxw'
    env['src'].write_bytes(b'x')
    rc, out, err = run(env, capsys)
    assert rc == 2 and '.gxw nie jest częścią' in err
