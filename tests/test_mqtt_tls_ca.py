import importlib.util
import shutil
import stat
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('mqtt_tls_ca', ROOT / 'tools' / 'mqtt_tls_ca.py')
ca = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ca)

pytestmark = pytest.mark.skipif(shutil.which('openssl') is None, reason='brak openssl')


def text(crt: Path) -> str:
    return subprocess.run(['openssl', 'x509', '-in', str(crt), '-noout', '-text'], check=True,
                          capture_output=True, text=True).stdout


@pytest.fixture
def pki(tmp_path):
    d, out = tmp_path / 'ca', tmp_path / 'ca' / 'hub'
    ca.main(['init', '--dir', str(d)])
    ca.main(['server', '--dir', str(d), '--out', str(out), '--ip', '192.0.2.226', '--dns', 'broker-host'])
    return d, out


def test_keys_private(pki):
    d, out = pki
    for k in (d / 'ca.key', out / 'server.key'):
        assert stat.S_IMODE(k.stat().st_mode) == 0o600


def test_chain_and_san(pki):
    d, out = pki
    r = subprocess.run(['openssl', 'verify', '-CAfile', str(d / 'ca.crt'), str(out / 'server.crt')],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    t = text(out / 'server.crt')
    assert 'IP Address:192.0.2.226' in t and 'DNS:broker-host' in t
    assert 'TLS Web Server Authentication' in t and 'CA:FALSE' in t
    assert 'prime256v1' in t or 'P-256' in t
    tc = text(d / 'ca.crt')
    assert 'CA:TRUE' in tc and 'Certificate Sign' in tc


def test_refuse_overwrite(pki):
    d, out = pki
    before = (d / 'ca.key').read_bytes()
    with pytest.raises(SystemExit):
        ca.main(['init', '--dir', str(d)])
    with pytest.raises(SystemExit):
        ca.main(['server', '--dir', str(d), '--out', str(out), '--ip', '192.0.2.226'])
    assert (d / 'ca.key').read_bytes() == before


def test_foreign_ca_rejected(pki, tmp_path):
    _, out = pki
    other = tmp_path / 'other'
    ca.main(['init', '--dir', str(other)])
    r = subprocess.run(['openssl', 'verify', '-CAfile', str(other / 'ca.crt'), str(out / 'server.crt')],
                       capture_output=True, text=True)
    assert r.returncode != 0


def test_server_needs_name(tmp_path):
    d = tmp_path / 'ca'
    ca.main(['init', '--dir', str(d)])
    with pytest.raises(SystemExit):
        ca.main(['server', '--dir', str(d), '--out', str(d / 'x')])


def _days(crt: Path) -> int:
    from datetime import datetime
    out = subprocess.run(['openssl', 'x509', '-in', str(crt), '-noout', '-startdate', '-enddate'], check=True,
                         capture_output=True, text=True).stdout.splitlines()
    f = lambda l: datetime.strptime(l.split('=', 1)[1].replace(' GMT', ''), '%b %d %H:%M:%S %Y')
    return (f(out[1]) - f(out[0])).days


def test_validity_periods(pki):
    d, out = pki
    assert _days(d / 'ca.crt') == ca.CA_DAYS            # 20 lat
    assert _days(out / 'server.crt') == ca.SERVER_DAYS  # 5 lat


def test_failed_generation_keeps_previous_pair(pki, monkeypatch):
    d, out = pki
    before = (out / 'server.key').read_bytes(), (out / 'server.crt').read_bytes()

    def boom(*a):
        if a[0] == 'x509':
            raise subprocess.CalledProcessError(1, 'openssl', stderr=b'test')
        return real(*a)
    real = ca._ssl
    monkeypatch.setattr(ca, '_ssl', boom)
    with pytest.raises(SystemExit, match='openssl'):
        ca.main(['server', '--dir', str(d), '--out', str(out), '--ip', '192.0.2.226', '--replace'])
    assert ((out / 'server.key').read_bytes(), (out / 'server.crt').read_bytes()) == before
    assert not [p for p in out.iterdir() if p.name.startswith('.new-')]
