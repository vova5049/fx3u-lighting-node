#!/usr/bin/env python3
"""Własne CA i certyfikat serwera MQTT (ECDSA P-256) przez `openssl` — dokument projektowy autora.

  python3 tools/mqtt_tls_ca.py init   --dir ~/.config/fx3u-node/ca
  python3 tools/mqtt_tls_ca.py server --dir ~/.config/fx3u-node/ca --out ~/.config/fx3u-node/ca/broker-host \\
      --ip 192.0.2.226 --dns broker-host

Klucze mają prawa 0600 i nigdy nie trafiają do repo. Do repo (firmware) idzie tylko publiczny `ca.crt`.
Istniejący plik = odmowa bez --replace. Para klucz + certyfikat powstaje w prywatnym katalogu tymczasowym i jest
publikowana pod blokadą (`.lock`, flock) dopiero po sukcesie; błąd zostawia poprzednią parę.
Ważność: CA 20 lat, serwer 5 lat (--days).
"""
from __future__ import annotations

import argparse
import contextlib
import fcntl
import os
import secrets
import subprocess
import tempfile
from pathlib import Path

CA_DAYS = 7300
SERVER_DAYS = 1825


def _ssl(*args: str) -> None:
    subprocess.run(['openssl', *args], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


@contextlib.contextmanager
def _pair(out: Path, names: tuple[str, str], replace: bool):
    """Lock `out`, check the targets, give a private temp dir; publish both files only when the body succeeds."""
    out.mkdir(parents=True, exist_ok=True, mode=0o700)
    with open(out / '.lock', 'a') as lk:
        fcntl.flock(lk, fcntl.LOCK_EX)
        targets = [out / n for n in names]
        for p in targets:
            if p.exists() and not replace:
                raise SystemExit(f'{p} istnieje; użyj --replace (po zrobieniu kopii)')
        with tempfile.TemporaryDirectory(dir=out, prefix='.new-') as t:   # mkdtemp: 0700
            yield Path(t)
            for n, p in zip(names, targets):
                os.chmod(Path(t) / n, 0o600 if n.endswith('.key') else 0o644)
                os.replace(Path(t) / n, p)


def _key(path: Path) -> None:
    """New P-256 key inside the private temp dir (umask 077 for openssl's own open)."""
    old = os.umask(0o077)
    try:
        _ssl('ecparam', '-name', 'prime256v1', '-genkey', '-noout', '-out', str(path))
    finally:
        os.umask(old)


def _ext(text: str, d: Path) -> Path:
    f = d / 'ext.cnf'
    f.write_text(text)
    return f


def init(d: Path, replace: bool = False, days: int = CA_DAYS, cn: str = 'fx3u-home-ca') -> None:
    with _pair(d, ('ca.key', 'ca.crt'), replace) as t:
        key, crt = t / 'ca.key', t / 'ca.crt'
        _key(key)
        ext = _ext('[v3]\nbasicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n'
                   'subjectKeyIdentifier=hash\n', t)
        csr = t / 'ca.csr'
        _ssl('req', '-new', '-key', str(key), '-subj', f'/CN={cn}', '-out', str(csr))
        _ssl('x509', '-req', '-in', str(csr), '-signkey', str(key), '-sha256', '-days', str(days),
             '-set_serial', str(secrets.randbits(63)), '-extfile', str(ext), '-extensions', 'v3', '-out', str(crt))


def server(d: Path, out: Path, ips: list[str], dns: list[str], replace: bool = False, days: int = SERVER_DAYS) -> None:
    if not ips and not dns:
        raise SystemExit('podaj co najmniej jedno --ip albo --dns')
    san = ','.join([f'IP:{i}' for i in ips] + [f'DNS:{n}' for n in dns])
    cn = (dns or ips)[0]
    with _pair(out, ('server.key', 'server.crt'), replace) as t:
        key, crt = t / 'server.key', t / 'server.crt'
        _key(key)
        ext = _ext('[v3]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n'
                   f'extendedKeyUsage=serverAuth\nsubjectAltName={san}\n', t)
        csr = t / 'server.csr'
        _ssl('req', '-new', '-key', str(key), '-subj', f'/CN={cn}', '-out', str(csr))
        _ssl('x509', '-req', '-in', str(csr), '-CA', str(d / 'ca.crt'), '-CAkey', str(d / 'ca.key'), '-sha256',
             '-days', str(days), '-set_serial', str(secrets.randbits(63)), '-extfile', str(ext), '-extensions', 'v3',
             '-out', str(crt))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    a_init = sub.add_parser('init')
    a_init.add_argument('--dir', required=True)
    a_init.add_argument('--days', type=int, default=CA_DAYS)
    a_init.add_argument('--replace', action='store_true')
    a_srv = sub.add_parser('server')
    a_srv.add_argument('--dir', required=True)
    a_srv.add_argument('--out', required=True)
    a_srv.add_argument('--ip', action='append', default=[])
    a_srv.add_argument('--dns', action='append', default=[])
    a_srv.add_argument('--days', type=int, default=SERVER_DAYS)
    a_srv.add_argument('--replace', action='store_true')
    a = ap.parse_args(argv)
    try:
        if a.cmd == 'init':
            init(Path(a.dir).expanduser(), a.replace, a.days)
        else:
            server(Path(a.dir).expanduser(), Path(a.out).expanduser(), a.ip, a.dns, a.replace, a.days)
    except subprocess.CalledProcessError as e:
        raise SystemExit(f'openssl: {e.stderr.decode(errors="replace").strip()}') from None
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
