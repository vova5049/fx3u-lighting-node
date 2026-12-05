#!/usr/bin/env python3
"""Test uprawnień ACL brokera: czy zapis/odczyt danym kontem dociera.

  python3 tools/mqtt_acl_test.py --host 127.0.0.1 --port 18830 --accounts konta.json --cases przypadki.json

konta.json:    {"<konto>": "<hasło>" | {"env": "<plik env 0600>"}}   (hasła tylko w pliku, nie w argumentach)
przypadki.json: [{"kind": "pub", "user": "fx3u_pc", "topic": "fx3u/plc1/cmd/deploy", "expect": false,
                  "observer": "homeassistant"},
                 {"kind": "sub", "user": "fx3u-ota", "topic": "fx3u/plc1/log", "expect": true,
                  "publisher": "homeassistant"}]

pub: `user` publikuje (QoS 1, bez retain) świeży identyfikator; `observer` subskrybuje (czeka na SUBACK) i mówi,
czy wiadomość doszła. sub: `user` subskrybuje, `publisher` publikuje. Broker 2.x odrzuca zabroniony zapis bez błędu
(MQTT 3.1.1), a zabronioną subskrypcję potwierdza SUBACK-iem, więc liczy się tylko dostarczenie.
Każdy przypadek ma dodatnią kontrolę: odbiorca musi dostać wiadomość konta `control` (domyślnie obserwator /
publikujący) na `control_topic` (domyślnie ten sam temat; dla `sub` z zabronionym tematem podaj temat dozwolony
temu kontu) — bez niej wynik „nie dociera” nic nie dowodzi.
login: `user` tylko się łączy. `expect`: true = CONNACK przyjęty; false = CONNACK z kodem odmowy (konto spoza
listenera); "tls" = błąd weryfikacji TLS; "transport" = brak CONNACK. Inny wynik = FAIL.
--ca <ca.crt>: połączenia przez TLS z weryfikacją certyfikatu i adresu (etap 2). Bez --ca tylko --host 127.0.0.1:
hasła nie idą jawnie przez sieć.
Wynik: tabela PASS/FAIL, exit 0 tylko gdy wszystko PASS.
"""
from __future__ import annotations

import argparse
import json
import secrets
import sys
import threading
import time
from pathlib import Path


def check_private(path: Path) -> None:
    """Files with passwords: a regular file of this user, no group/other rights."""
    import os
    import stat
    st = os.stat(path)
    if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid() or st.st_mode & 0o077:
        raise SystemExit(f'{path}: plik z hasłem musi być zwykłym plikiem użytkownika z prawami 0600')


def load_accounts(path: Path) -> dict[str, str]:
    check_private(path)
    raw = json.loads(path.read_text())
    out = {}
    for user, v in raw.items():
        if isinstance(v, dict):
            check_private(Path(v['env']).expanduser())
            env = dict(line.split('=', 1) for line in Path(v['env']).expanduser().read_text().splitlines() if '=' in line)
            if env['mqtt_user'].strip() != user:
                raise SystemExit(f'{v["env"]}: konto {env["mqtt_user"].strip()} zamiast {user}')
            out[user] = env['mqtt_pass'].strip()
        else:
            out[user] = v
    return out


class Refused(RuntimeError):
    """The broker answered CONNACK with a failure reason code."""


class Conn:
    """One paho connection with a SUBACK and a message wait."""

    def __init__(self, host, port, user, password, factory=None, ca=None):
        if factory is None:
            import paho.mqtt.client as mqtt
            factory = lambda: mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id='acltest-' + secrets.token_hex(4))
        self.c = factory()
        if ca:
            sys.path.insert(0, str(Path(__file__).resolve().parent))
            from fxmqtt import tls_context
            self.c.tls_set_context(tls_context(ca))
        self.c.username_pw_set(user, password)
        self.got: list[tuple[str, bytes]] = []
        self.suback = threading.Event()
        self.connected = threading.Event()
        self.rc = None
        self.c.on_connect = self._on_connect
        self.c.on_message = lambda _c, _u, m: self.got.append((m.topic, bytes(m.payload)))
        self.c.on_subscribe = lambda *_a: self.suback.set()
        self.c.connect(host, port, 30)
        self.c.loop_start()
        if not self.connected.wait(10):
            self.close()
            raise RuntimeError(f'{user}: brak CONNACK w 10 s')
        if self.rc:
            self.close()
            raise Refused(f'{user}: broker odrzucił połączenie ({self.rc})')

    def _on_connect(self, _c, _u, _f, rc, _p=None):
        self.rc = rc if (getattr(rc, 'is_failure', False) or (isinstance(rc, int) and rc != 0)) else None
        self.connected.set()

    def sub(self, topic):
        self.suback.clear()
        self.c.subscribe(topic, qos=1)
        if not self.suback.wait(10):
            raise RuntimeError(f'brak SUBACK dla {topic}')

    def pub(self, topic, payload: bytes):
        info = self.c.publish(topic, payload, qos=1)
        info.wait_for_publish(10)
        if not info.is_published():  # no PUBACK = the probe never reached the broker
            raise RuntimeError(f'brak PUBACK dla {topic}')

    def seen(self, payload: bytes) -> bool:
        return any(p == payload for _t, p in self.got)

    def close(self):
        self.c.loop_stop()
        self.c.disconnect()


def run_login(case, accounts, host, port, factory=None, ca=None):
    import ssl
    try:
        Conn(host, port, case['user'], accounts[case['user']], factory, ca).close()
        got = True
    except Refused:
        got = False
    except ssl.SSLError:
        got = 'tls'
    except (RuntimeError, OSError):
        got = 'transport'
    return got == case['expect'], got, True


def run_case(case, accounts, host, port, wait=1.5, factory=None, ca=None):
    kind, user, topic = case['kind'], case['user'], case.get('topic', '')
    if kind == 'login':
        return run_login(case, accounts, host, port, factory, ca)
    other = case.get('observer') if kind == 'pub' else case.get('publisher')
    other = other or 'homeassistant'
    control = case.get('control', other)
    rx_user, tx_user = (other, user) if kind == 'pub' else (user, other)
    rx = Conn(host, port, rx_user, accounts[rx_user], factory, ca)
    tx = Conn(host, port, tx_user, accounts[tx_user], factory, ca)
    ctl = tx if control == tx_user else Conn(host, port, control, accounts[control], factory, ca)
    try:
        ctl_topic = case.get('control_topic', topic)
        rx.sub(topic)
        if ctl_topic != topic:
            rx.sub(ctl_topic)
        probe = b'acltest-' + secrets.token_hex(8).encode()
        check = b'acltest-ctl-' + secrets.token_hex(8).encode()
        tx.pub(topic, probe)
        ctl.pub(ctl_topic, check)
        end = time.time() + wait
        while time.time() < end and not (rx.seen(probe) and rx.seen(check)):
            time.sleep(0.05)
        got, ctl_ok = rx.seen(probe), rx.seen(check)
    finally:
        for c in {id(x): x for x in (rx, tx, ctl)}.values():
            c.close()
    ok = ctl_ok and got == case['expect']
    return ok, got, ctl_ok


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host', default='127.0.0.1')
    ap.add_argument('--port', type=int, default=18830)
    ap.add_argument('--accounts', required=True)
    ap.add_argument('--cases', required=True)
    ap.add_argument('--wait', type=float, default=1.5)
    ap.add_argument('--ca', help='ca.crt: połączenia przez TLS')
    a = ap.parse_args(argv)
    if not a.ca and a.host != '127.0.0.1':
        raise SystemExit('bez --ca tylko --host 127.0.0.1 (hasło nie może iść jawnie przez sieć)')
    accounts = load_accounts(Path(a.accounts))
    cases = json.loads(Path(a.cases).read_text())
    fails = 0
    for case in cases:
        try:
            ok, got, ctl_ok = run_case(case, accounts, a.host, a.port, a.wait, ca=a.ca)
            note = (got if isinstance(got, str) else 'dociera' if got else 'nie dociera') + \
                ('' if ctl_ok else ', BRAK KONTROLI')
        except RuntimeError as e:
            ok, note = False, str(e)
        fails += not ok
        want = case['expect'] if isinstance(case['expect'], str) else 'dociera' if case['expect'] else 'nie dociera'
        print(f"{'PASS' if ok else 'FAIL'}  {case['kind']:3} {case['user']:16} {case.get('topic', '(logowanie)'):45} oczekiwane: {want:11} wynik: {note}")
    print(f'{len(cases) - fails}/{len(cases)} PASS')
    return 0 if fails == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
