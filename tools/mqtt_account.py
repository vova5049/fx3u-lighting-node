#!/usr/bin/env python3
"""Nowe konto MQTT dla brokera mosquitto 2.x bez hasła w argumentach i na ekranie.

  set -o pipefail   # błąd generatora = błąd całego potoku
  python3 tools/mqtt_account.py fx3u_pc ~/.config/fx3u-node/mqtt-broker-host-pc.env \
      | ssh broker-host 'sudo tee -a /etc/mosquitto/passwd >/dev/null'
Jedno uruchomienie na konto naraz (bez blokady: narzędzie ręczne).

Generuje losowe hasło, zapisuje plik dla klienta (0600, atomowo; istniejący plik = odmowa bez --replace)
i wypisuje na stdout TYLKO linię `użytkownik:$7$101$sól$skrót` (PBKDF2-SHA512, jak mosquitto_passwd).
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import os
import re
import secrets
import tempfile
import sys
from pathlib import Path

ITERATIONS = 101  # jak istniejące wpisy w /etc/mosquitto/passwd (mosquitto 2.0.21)
USER_RE = re.compile(r'[A-Za-z0-9_-]{1,64}')


def hash_line(user: str, password: str, salt: bytes | None = None, iterations: int = ITERATIONS) -> str:
    if not USER_RE.fullmatch(user):
        raise ValueError('nazwa konta: [A-Za-z0-9_-], 1..64 znaki')
    salt = salt if salt is not None else secrets.token_bytes(12)
    dk = hashlib.pbkdf2_hmac('sha512', password.encode(), salt, iterations, 64)
    return f'{user}:$7${iterations}${base64.b64encode(salt).decode()}${base64.b64encode(dk).decode()}'


def verify(line: str, password: str) -> bool:
    user, rest = line.strip().split(':', 1)
    _, kind, it, salt, dk = rest.split('$')
    if kind != '7':
        return False
    calc = hash_line(user, password, base64.b64decode(salt), int(it))
    return hmac.compare_digest(calc, line.strip())


def write_env(path: Path, user: str, password: str, replace: bool) -> None:
    """Atomic 0600 write. A new random temp name (mkstemp: O_EXCL, never follows a link); without --replace the
    final step is os.link, which fails if the target exists, so a parallel run cannot overwrite."""
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    fd, tmp = tempfile.mkstemp(prefix=f'.{path.name}.', dir=path.parent)
    try:
        os.fchmod(fd, 0o600)
        with os.fdopen(fd, 'w') as f:
            f.write(f'mqtt_user={user}\nmqtt_pass={password}\n')
            f.flush()
            os.fsync(f.fileno())
        if replace:
            os.replace(tmp, path)
        else:
            try:
                os.link(tmp, path)
            except FileExistsError:
                raise SystemExit(f'{path} istnieje; użyj --replace (po zrobieniu kopii)') from None
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('user')
    ap.add_argument('env_file')
    ap.add_argument('--replace', action='store_true')
    a = ap.parse_args(argv)
    password = secrets.token_urlsafe(24)       # 32 znaki
    line = hash_line(a.user, password)
    write_env(Path(a.env_file).expanduser(), a.user, password, a.replace)
    sys.stdout.write(line + '\n')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
