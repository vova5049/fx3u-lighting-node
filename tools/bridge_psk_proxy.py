#!/usr/bin/env python3.13
"""Lokalny pośrednik mostu 5020 węzła fx3u-node przez TLS 1.2 PSK. Wymaga Pythona 3.13+ (`ssl.SSLContext.set_psk_client_callback`).

  python3.13 tools/bridge_psk_proxy.py --secrets firmware/fx3u-node/provision/secrets-plc1.env --node <ip węzła>
  # potem: Session.open('socket://127.0.0.1:5020', ...)   (most uzbrojony z HA: cmd/deploy ON)

Klucz stacji = HMAC-SHA256(link_key, "fx3u-bridge-5020|" + station) — jak `fx_bridge_key` w firmware (fxcore).
`link_key` i `station` z pliku sekretów (0600); klucz nie trafia do argumentów ani na wyjście. Nasłuch tylko na
127.0.0.1. Jedna sesja (domyślnie), potem koniec.
"""
from __future__ import annotations

import argparse
import hashlib
import hmac
import os
import socket
import ssl
import stat
import sys
import select
from pathlib import Path

LABEL = b'fx3u-bridge-5020|'
CIPHER = 'PSK-AES128-GCM-SHA256'


def bridge_key(link_key: bytes, station: str) -> bytes:
    if len(link_key) != 32 or not station or len(station) >= 32:
        raise ValueError('link_key: 32 B, station: 1..31 znaków')
    return hmac.new(link_key, LABEL + station.encode(), hashlib.sha256).digest()


def load_secrets(path: Path) -> tuple[bytes, str]:
    st = os.stat(path)
    if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid() or st.st_mode & 0o077:
        raise SystemExit(f'{path}: plik sekretów musi być zwykłym plikiem użytkownika z prawami 0600')
    env = {k.strip(): v.strip() for k, v in
           (line.split('=', 1) for line in path.read_text().splitlines() if '=' in line and not line.startswith('#'))}
    try:
        return bytes.fromhex(env['link_key']), env['station']
    except (KeyError, ValueError):
        raise SystemExit(f'{path}: brak poprawnych pól link_key / station') from None


def client_context(station: str, key: bytes) -> ssl.SSLContext:
    if not hasattr(ssl.SSLContext, 'set_psk_client_callback'):
        raise SystemExit('potrzebny Python 3.13+ (TLS-PSK): uruchom przez python3.13')
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.check_hostname = False          # PSK: no certificates; the key itself authenticates both sides
    ctx.verify_mode = ssl.CERT_NONE
    ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.set_ciphers(CIPHER)
    ctx.set_psk_client_callback(lambda _hint: (station, key))
    return ctx


def session(local: socket.socket, node: str, port: int, ctx: ssl.SSLContext, timeout: float = 5.0) -> tuple[int, int]:
    """One session; returns bytes (to the node, from the node). One I/O loop owns the TLS socket;
    a transfer error is raised to the caller, a clean EOF on either side ends the session."""
    raw = socket.create_connection((node, port), timeout=timeout)
    try:
        tls = ctx.wrap_socket(raw)      # handshake now: a wrong key fails here, before any PLC byte
    except BaseException:
        raw.close()
        raise
    tls.settimeout(None)
    up = down = 0
    try:
        while True:
            ready = [tls] if tls.pending() else select.select([local, tls], [], [], 1.0)[0]
            if tls in ready:
                b = tls.recv(4096)       # blocking: returns a whole decrypted record
                if not b:
                    return up, down
                local.sendall(b)
                down += len(b)
            if local in ready:
                b = local.recv(4096)
                if not b:
                    return up, down
                tls.sendall(b)
                up += len(b)
    finally:
        for s in (tls, local):
            try:
                s.close()
            except OSError:
                pass


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--secrets', required=True, help='plik sekretów węzła (link_key, station), 0600')
    ap.add_argument('--node', required=True, help='adres IP węzła')
    ap.add_argument('--port', type=int, default=5020)
    ap.add_argument('--listen', type=int, default=5020, help='port na 127.0.0.1')
    ap.add_argument('--loop', action='store_true', help='wiele sesji po kolei (domyślnie jedna)')
    a = ap.parse_args(argv)
    link_key, station = load_secrets(Path(a.secrets))
    ctx = client_context(station, bridge_key(link_key, station))
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(('127.0.0.1', a.listen))
    ls.listen(1)
    print(f'most {station} → {a.node}:{a.port} przez TLS-PSK; połącz: socket://127.0.0.1:{a.listen}', flush=True)
    while True:
        local, _ = ls.accept()
        try:
            up, down = session(local, a.node, a.port, ctx)
            print(f'sesja zakończona: {up} B do węzła, {down} B z węzła', flush=True)
        except (ssl.SSLError, OSError) as e:
            local.close()
            print(f'sesja nieudana (uwierzytelnienie, połączenie albo transmisja): {type(e).__name__}: {e}', file=sys.stderr)
            if not a.loop:
                return 1
        if not a.loop:
            return 0


if __name__ == '__main__':
    raise SystemExit(main())
