"""tools/mqtt_account.py — skrót zgodny z mosquitto_passwd (wektor z broker-host, mosquitto 2.0.21)."""
import stat
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import mqtt_account as ma  # noqa: E402

# mosquitto_passwd -c -b plik vector test  (2026-12-04, broker-host); hasło testowe, nie sekret
VECTOR = ('vector:$7$101$2U6GZM/gWeWDr1FS$bhtEcum7oTRR9WOZS29AHh6XFYd20wQBiqxNvNgYzcn7KcjjCMJk6p8S+goDYkeRcPi7'
          '+ekxzS3aDGyuOTTkJg==')


def test_matches_mosquitto_passwd_vector():
    assert ma.verify(VECTOR, 'test')
    assert not ma.verify(VECTOR, 'test2')


def test_format_like_broker_entries():
    line = ma.hash_line('fx3u_pc', 'x')
    user, rest = line.split(':', 1)
    parts = rest.split('$')
    assert user == 'fx3u_pc' and parts[1] == '7' and parts[2] == '101'
    assert len(parts[3]) == 16 and len(parts[4]) == 88          # 12 B soli, 64 B skrótu (jak na broker-host)
    assert ma.verify(line, 'x')


def test_bad_user():
    with pytest.raises(ValueError):
        ma.hash_line('a:b', 'x')


def test_cli_writes_env_0600_and_prints_only_hash(tmp_path, capsys):
    env = tmp_path / 'm.env'
    assert ma.main(['fx3u_pc', str(env)]) == 0
    out = capsys.readouterr()
    text = env.read_text()
    pw = text.split('mqtt_pass=')[1].strip()
    assert text.startswith('mqtt_user=fx3u_pc\n') and len(pw) == 32
    assert stat.S_IMODE(env.stat().st_mode) == 0o600
    assert pw not in out.out and pw not in out.err
    assert ma.verify(out.out.strip(), pw)
    with pytest.raises(SystemExit):
        ma.main(['fx3u_pc', str(env)])                          # bez --replace nie nadpisuje


def test_replace_keeps_0600_and_leaves_no_temp(tmp_path):
    env = tmp_path / 'm.env'
    env.write_text('old\n')
    env.chmod(0o644)
    (tmp_path / 'm.env.tmp').write_text('stary plik tymczasowy\n')   # dawna stała nazwa nie przeszkadza
    assert ma.main(['fx3u_pc', str(env), '--replace']) == 0
    assert stat.S_IMODE(env.stat().st_mode) == 0o600 and 'mqtt_user=fx3u_pc' in env.read_text()
    assert sorted(x.name for x in tmp_path.iterdir()) == ['m.env', 'm.env.tmp']


def test_no_replace_refuses_existing_link_target(tmp_path):
    target = tmp_path / 'inny'
    target.write_text('nie ruszać\n')
    env = tmp_path / 'm.env'
    env.symlink_to(target)
    with pytest.raises(SystemExit):
        ma.main(['fx3u_pc', str(env)])
    assert target.read_text() == 'nie ruszać\n'
    assert sorted(x.name for x in tmp_path.iterdir()) == ['inny', 'm.env']


def test_acl_test_accounts_env_must_match_user(tmp_path):
    import json
    import mqtt_acl_test as t
    env = tmp_path / 'e.env'
    env.write_text('mqtt_user=fx3u_pc\nmqtt_pass=abc\n')
    acc = tmp_path / 'a.json'
    acc.write_text(json.dumps({'fx3u_pc': {'env': str(env)}, 'homeassistant': 'x'}))
    with pytest.raises(SystemExit):                 # 0644: odmowa
        t.load_accounts(acc)
    env.chmod(0o600)
    acc.chmod(0o600)
    assert t.load_accounts(acc) == {'fx3u_pc': 'abc', 'homeassistant': 'x'}
    acc.write_text(json.dumps({'fx3u-ota': {'env': str(env)}}))
    with pytest.raises(SystemExit):
        t.load_accounts(acc)


def test_target_acl_has_no_inline_comments():
    acl = (Path(__file__).resolve().parents[1] / 'docs/infra/mosquitto-acl.conf').read_text().splitlines()
    for line in acl:                      # mosquitto: wszystko po 'user ' to nazwa konta
        if line.startswith('user '):
            assert len(line.split()) == 2, line
        if line.startswith('topic '):
            assert len(line.split()) == 3, line


def test_creds_refuse_world_readable_env(tmp_path):
    import fxmqtt as gm
    from fxmqtt import MqttToolError as GxwError
    env = tmp_path / 'e.env'
    env.write_text('mqtt_user=u\nmqtt_pass=p\n')
    env.chmod(0o644)
    with pytest.raises(GxwError):
        gm.creds(env)
    env.chmod(0o600)
    assert gm.creds(env) == ('u', 'p')


def test_publish_retained_refused_puback_is_error(monkeypatch):
    import fxmqtt as gm
    from fxmqtt import MqttToolError as GxwError
    monkeypatch.setattr(gm, 'REQUIRE_TLS', False)   # fałszywy klient bez TLS

    class RC:
        is_failure = True

        def __str__(self):
            return 'Not authorized'

    class Info:
        def wait_for_publish(self, _t):
            pass

        def is_published(self):
            return True

    class C:
        def username_pw_set(self, *_a): pass
        def connect(self, *_a): pass
        def loop_start(self): pass
        def loop_stop(self): pass
        def disconnect(self): pass

        def publish(self, *_a, **_k):
            self.on_publish(self, None, 1, RC(), None)
            return Info()

    with pytest.raises(GxwError, match='odrzucił'):
        gm.publish_retained('fx3u/plc1/cmd/deploy', b'x', client_factory=C, creds_fn=lambda: ('u', 'p'))


def test_lan_acl_only_wled_and_no_inline_comments():
    root = Path(__file__).resolve().parents[1] / 'docs/infra'
    lan = (root / 'mosquitto-acl-lan.conf').read_text().splitlines()
    users = [l.split()[1] for l in lan if l.startswith('user ')]
    assert users == ['wled_example']                    # na 1883 z LAN tylko WLED
    for line in lan:
        if line.startswith('topic '):
            assert len(line.split()) == 3, line
    conf = (root / 'mosquitto-local.conf').read_text()
    assert 'per_listener_settings true' in conf
    assert 'listener 1883 127.0.0.1' in conf and 'listener 8883 192.0.2.226' in conf
    lan_block = conf.split('listener 1883 192.0.2.226', 1)[1].split('listener ', 1)[0]
    assert 'passwd-lan' in lan_block and 'acl-lan' in lan_block


def _env(tmp_path, text):
    env = tmp_path / 'e.env'
    env.write_text(text)
    env.chmod(0o600)
    return env


def test_creds_tls_settings(tmp_path, monkeypatch):
    import fxmqtt as gm
    ca = tmp_path / 'ca.crt'
    ca.write_text('x')
    cr = gm.creds(_env(tmp_path, f'mqtt_user=u\nmqtt_pass=p\nmqtt_ca={ca}\n'))
    assert cr == ('u', 'p') and cr.ca == ca and cr.port == 8883
    assert gm.tls_params(cr) == (ca, 8883)
    cr = gm.creds(_env(tmp_path, 'mqtt_user=u\nmqtt_pass=p\n'))
    assert gm.REQUIRE_TLS                      # od fazy A (2026-12-04) PC łączy się tylko przez TLS
    monkeypatch.setattr(gm, 'REQUIRE_TLS', False)
    assert gm.tls_params(cr) == (None, 1883)


def test_require_tls_refuses_plain(tmp_path, monkeypatch):
    import fxmqtt as gm
    from fxmqtt import MqttToolError as GxwError
    monkeypatch.setattr(gm, 'REQUIRE_TLS', True)
    with pytest.raises(GxwError, match='bez TLS'):
        gm.tls_params(gm.creds(_env(tmp_path, 'mqtt_user=u\nmqtt_pass=p\n')))
    with pytest.raises(GxwError, match='brak pliku CA'):
        gm.tls_params(gm.Creds('u', 'p', tmp_path / 'nie-ma.crt'))


def test_connect_uses_tls_and_port(tmp_path):
    import fxmqtt as gm
    ca = tmp_path / 'ca.crt'
    ca.write_text('x')
    seen = {}

    class C:
        def tls_set_context(self, ctx): seen['tls'] = ctx
        def username_pw_set(self, *_a): pass
        def connect(self, host, port, _k): seen['port'] = port

    import types
    orig = gm.tls_context
    gm.tls_context = lambda c: types.SimpleNamespace(ca=c)
    try:
        gm._connect(C, lambda: gm.Creds('u', 'p', ca))
    finally:
        gm.tls_context = orig
    assert seen['tls'].ca == ca and seen['port'] == 8883


def test_acl_login_case():
    import mqtt_acl_test as mt

    import ssl

    def conn_raising(exc):
        class C:
            def __init__(self, *_a, **_k):
                raise exc
        return C

    orig = mt.Conn
    acc = {'fx3u_pc': 'x'}
    case = lambda e: {'kind': 'login', 'user': 'fx3u_pc', 'expect': e}
    try:
        mt.Conn = conn_raising(mt.Refused('rc 5'))           # CONNACK z kodem odmowy
        assert mt.run_case(case(False), acc, 'h', 1)[:2] == (True, False)
        assert not mt.run_case(case(True), acc, 'h', 1)[0]
        mt.Conn = conn_raising(RuntimeError('brak CONNACK'))  # transport != odmowa konta
        assert mt.run_case(case(False), acc, 'h', 1)[:2] == (False, 'transport')
        assert mt.run_case(case('transport'), acc, 'h', 1)[0]
        mt.Conn = conn_raising(ssl.SSLCertVerificationError('x'))
        assert mt.run_case(case('tls'), acc, 'h', 1)[:2] == (True, 'tls')
        assert not mt.run_case(case(False), acc, 'h', 1)[0]
    finally:
        mt.Conn = orig


def test_acl_test_refuses_plain_over_network(tmp_path):
    import mqtt_acl_test as mt
    with pytest.raises(SystemExit, match='127.0.0.1'):
        mt.main(['--host', '192.0.2.226', '--port', '1883', '--accounts', 'x', '--cases', 'y'])


def test_tls_context_strict(tmp_path):
    import ssl
    import subprocess
    import fxmqtt as gm
    ca = tmp_path / 'ca.crt'
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes',
                    '-keyout', str(tmp_path / 'k'), '-subj', '/CN=t', '-days', '1', '-out', str(ca)],
                   check=True, capture_output=True)
    ctx = gm.tls_context(ca)
    assert ctx.verify_mode == ssl.CERT_REQUIRED and ctx.check_hostname
    assert not ctx.hostname_checks_common_name
    assert ctx.minimum_version >= ssl.TLSVersion.TLSv1_2
