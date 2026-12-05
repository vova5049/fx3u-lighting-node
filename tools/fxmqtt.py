"""Mały klient MQTT do brokera domowego (broker-host): odczyt tematów i publikacja retained.

Dane logowania z ~/.config/fx3u-node/mqtt-broker-host.env (0600), czytane jako dane, bez `source`.
TLS: `mqtt_ca=<ścieżka ca.crt>` w pliku env włącza TLS
z weryfikacją certyfikatu i adresu brokera, port `mqtt_port` (domyślnie 8883). Gdy REQUIRE_TLS, brak CA = błąd.
Hasło nigdy w argumentach, w komunikatach błędów ani na wyjściu. Klienta można podmienić (testy).
"""
from __future__ import annotations

import time
from pathlib import Path



class MqttToolError(Exception):
    """Błąd narzędzia MQTT (logowanie, TLS, ACL, brak odpowiedzi). `gxw.MqttToolError` to ta sama klasa."""

MQTT_ENV = Path.home() / '.config/fx3u-node/mqtt-broker-host.env'
MQTT_HOST = '192.0.2.226'
REQUIRE_TLS = True  # od 2026-12-04 (faza A, listener 8883); bez jawnego MQTT z PC


class Creds(tuple):
    """(user, password) that unpacks like before, plus the TLS settings from the same env file."""

    def __new__(cls, user: str, password: str, ca: Path | None = None, port: int | None = None):
        obj = super().__new__(cls, (user, password))
        obj.ca = ca
        obj.port = port or (8883 if ca else 1883)
        return obj


def client() -> object:
    # MQTT 5: the broker returns a reason code in PUBACK (0x87 = not authorized), so a publish the ACL refuses is
    # an error here, not a silent drop (MQTT 3.1.1 behaviour, 2026-12-04).
    import paho.mqtt.client as mqtt
    return mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, protocol=mqtt.MQTTv5)


def check_private(path: Path) -> None:
    """A secrets file must be a regular file of this user without group/other rights."""
    import os
    import stat
    st = os.stat(path)
    if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid() or st.st_mode & 0o077:
        raise MqttToolError(f'{path}: plik z hasłem musi być zwykłym plikiem użytkownika z prawami 0600')


def creds(env_path: Path | None = None) -> Creds:
    path = env_path or MQTT_ENV
    try:
        check_private(path)
        env = {k.strip(): v.strip() for k, v in
               (line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)}
        ca = Path(env['mqtt_ca']).expanduser() if env.get('mqtt_ca') else None
        port = int(env['mqtt_port']) if env.get('mqtt_port') else None
        return Creds(env['mqtt_user'], env['mqtt_pass'], ca, port)
    except (OSError, KeyError, ValueError) as e:
        raise MqttToolError(f'brak danych logowania MQTT ({path}): {type(e).__name__}') from None


def tls_context(ca):
    """Client context: our CA only, host name / IP from SAN (no CN fallback), TLS 1.2 minimum."""
    import ssl
    ctx = ssl.create_default_context(cafile=str(ca))
    ctx.hostname_checks_common_name = False
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    return ctx


def tls_params(cr) -> tuple[Path | None, int]:
    ca, port = getattr(cr, 'ca', None), getattr(cr, 'port', 1883)
    if ca is None and REQUIRE_TLS:
        raise MqttToolError('brak mqtt_ca w pliku env: połączenie bez TLS jest wyłączone')
    if ca is not None and not Path(ca).is_file():
        raise MqttToolError(f'brak pliku CA {ca}')
    return ca, port


def _connect(client_factory, creds_fn):
    fail: list[str] = []

    def on_connect(_c, _u, _f, rc, _p=None):
        if getattr(rc, 'is_failure', False) or (isinstance(rc, int) and rc != 0):
            fail.append(f'broker odrzucił połączenie ({rc})')

    cr = creds_fn()
    user, pw = cr
    ca, port = tls_params(cr)
    c = client_factory()
    if ca is not None:
        c.tls_set_context(tls_context(ca))
    c.username_pw_set(user, pw)
    c.on_connect = on_connect
    try:
        c.connect(MQTT_HOST, port, 30)
    except OSError as e:
        raise MqttToolError(f'broker MQTT {MQTT_HOST} niedostępny: {type(e).__name__}') from None
    return c, fail


def get(topics: list[str], timeout: float = 10.0, client_factory=client, creds_fn=creds,
        settle: float = 1.0) -> dict[str, bytes]:
    """Odczyt tematów (zwykle retained). Nowsza wiadomość zastępuje starszą; po odebraniu wszystkich
    jeszcze `settle` s nasłuchu. Brak któregoś tematu po `timeout` = MqttToolError."""
    got: dict[str, bytes] = {}
    want = set(topics)
    c, fail = _connect(client_factory, creds_fn)

    def on_message(_c, _u, m):
        if m.topic in want:          # obce tematy ignorowane
            got[m.topic] = m.payload
    c.on_message = on_message
    for t in topics:
        c.subscribe(t, qos=1)
    end = time.time() + timeout
    try:
        while time.time() < end and len(got) < len(want) and not fail:
            c.loop(0.2)
        stop = time.time() + settle
        while time.time() < stop and not fail:
            c.loop(0.2)
    finally:
        c.disconnect()
    if fail:
        raise MqttToolError(fail[0])
    for t in topics:
        if t not in got:
            raise MqttToolError(f'brak {t} w {timeout:.0f} s')
    return got


def publish_retained(topic: str, payload: bytes, client_factory=client, creds_fn=creds, timeout: float = 10.0) -> None:
    c, fail = _connect(client_factory, creds_fn)
    refused: list[str] = []

    def on_publish(_c, _u, _mid, rc=None, _p=None):
        if getattr(rc, 'is_failure', False):
            refused.append(str(rc))

    c.on_publish = on_publish
    c.loop_start()
    try:
        info = c.publish(topic, payload, qos=1, retain=True)
        info.wait_for_publish(timeout)
        if not info.is_published():
            raise MqttToolError(f'publikacja {topic} niepotwierdzona w {timeout:.0f} s')
        if refused:
            raise MqttToolError(f'broker odrzucił publikację {topic}: {refused[0]} (ACL konta?)')
    finally:
        c.loop_stop()
        c.disconnect()
    if fail:
        raise MqttToolError(fail[0])
