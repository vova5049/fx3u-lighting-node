"""tools/bridge_psk_proxy.py: klucz stacji (wektory wspólne z host/test_links.c) i sesja TLS-PSK z serwerem testowym.

Sesja wymaga Pythona 3.13+ (PSK w module ssl); test uruchamia ją w python3.13, gdy jest dostępny.
"""
import importlib.util
import os
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bridge_psk_proxy', ROOT / 'tools' / 'bridge_psk_proxy.py')
bp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bp)


def test_key_vectors_match_firmware():
    assert bp.bridge_key(bytes(range(32)), 'plc1').hex() == \
        '4aceecc75207bb9e8783ef122e9e3ba72b16b3a8e91a4edbdfeec510a993cac2'
    assert bp.bridge_key(bytes([0xa5]) * 32, 'plc2').hex() == \
        'c1e9a86a0021e5e7ae5f09ecd618c77ec5618a54124c7f6dc73e195eb546b93c'
    with pytest.raises(ValueError):
        bp.bridge_key(bytes(31), 'plc1')
    with pytest.raises(ValueError):
        bp.bridge_key(bytes(32), '')


def test_secrets_0600_and_fields(tmp_path):
    f = tmp_path / 's.env'
    f.write_text('station=plc1\nlink_key=' + '00' * 32 + '\n')
    f.chmod(0o644)
    with pytest.raises(SystemExit):
        bp.load_secrets(f)
    f.chmod(0o600)
    assert bp.load_secrets(f) == (bytes(32), 'plc1')
    f.write_text('station=plc1\n')
    with pytest.raises(SystemExit):
        bp.load_secrets(f)


PY313 = shutil.which('python3.13')

SESSION = textwrap.dedent('''
    import importlib.util, socket, ssl, sys, threading
    spec = importlib.util.spec_from_file_location('bp', sys.argv[1]); bp = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bp)
    good = bp.bridge_key(bytes(range(32)), 'plc1')
    # stand-in for the node: TLS 1.2 PSK server, echo with a prefix
    srv = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    srv.minimum_version = srv.maximum_version = ssl.TLSVersion.TLSv1_2
    srv.set_ciphers(bp.CIPHER)
    srv.set_psk_server_callback(lambda ident: good if ident == 'plc1' else b'')
    ls = socket.socket(); ls.bind(('127.0.0.1', 0)); ls.listen(4); port = ls.getsockname()[1]
    def node():
        while True:
            c, _ = ls.accept()
            try:
                t = srv.wrap_socket(c, server_side=True)
                d = t.recv(100); t.sendall(b'PLC:' + d); t.close()
            except (ssl.SSLError, OSError):
                c.close()
    threading.Thread(target=node, daemon=True).start()
    def run(key, ident='plc1'):
        a, b = socket.socketpair()
        res = {}
        th = threading.Thread(target=lambda: res.update(n=bp.session(b, '127.0.0.1', port, bp.client_context(ident, key))))
        th.start(); a.sendall(b'\\x05'); a.settimeout(3); got = a.recv(100)
        th.join(5)
        return got, res.get('n')
    print('good', run(good))
    try:
        bp.session(socket.socketpair()[1], '127.0.0.1', port, bp.client_context('plc1', bytes(32)))
        print('badkey', 'connected')
    except ssl.SSLError:
        print('badkey', 'refused')
    try:
        bp.session(socket.socketpair()[1], '127.0.0.1', port, bp.client_context('plc2', good))
        print('badident', 'connected')
    except ssl.SSLError:
        print('badident', 'refused')
''')


@pytest.mark.skipif(PY313 is None, reason='brak python3.13 (TLS-PSK)')
def test_tls_psk_session(tmp_path):
    script = tmp_path / 's.py'
    script.write_text(SESSION)
    r = subprocess.run([PY313, '-I', str(script), str(ROOT / 'tools' / 'bridge_psk_proxy.py')],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    out = dict(line.split(' ', 1) for line in r.stdout.splitlines())
    assert out['good'] == "(b'PLC:\\x05', (1, 5))"   # echo and byte counts; node closed after the answer
    assert out['badkey'] == 'refused'
    assert out['badident'] == 'refused'
