"""HA fx3u_links: pure functions (validate_plc, encode_plc, build_blob) against tools/links_tool.py.

Home Assistant is not installed here: its modules are stubbed, only the pure functions are used."""
import importlib.util
import json
import sys
import types
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import links_tool  # noqa: E402


def _load():
    for name in ('homeassistant', 'homeassistant.components', 'homeassistant.components.mqtt',
                 'homeassistant.components.panel_custom', 'homeassistant.components.websocket_api',
                 'homeassistant.components.frontend', 'homeassistant.components.http', 'homeassistant.core',
                 'homeassistant.helpers', 'homeassistant.helpers.config_validation', 'homeassistant.helpers.storage',
                 'voluptuous'):
        m = sys.modules.setdefault(name, types.ModuleType(name))
        for attr in ('mqtt', 'panel_custom', 'websocket_api', 'add_extra_js_url', 'StaticPathConfig', 'HomeAssistant',
                     'callback', 'Store', 'Schema', 'Required', 'Optional', 'All', 'ALLOW_EXTRA', 'ensure_list', 'string'):
            if not hasattr(m, attr):
                setattr(m, attr, lambda *a, **k: (a[0] if a else None))
    sys.modules['homeassistant.helpers'].config_validation = sys.modules['homeassistant.helpers.config_validation']
    spec = importlib.util.spec_from_file_location('fx3u_links', ROOT / 'ha/custom_components/fx3u_links/__init__.py')
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


HA = _load()


def test_plc_rows_match_the_tool():
    p1 = links_tool.defaults('PLC1')
    assert HA.validate_plc({'plc1': p1}) == {'plc1': [dict(r, zones=sorted(r['zones'])) for r in p1]}
    assert HA.encode_plc(p1) == links_tool.encode_plc(p1)


@pytest.mark.parametrize('row', [
    {'type': 'single', 'in': 1, 'zones': [1], 'action': 'follow'},
    {'type': 'long', 'in': 1, 'zones': [1], 'action': 'toggle'},
    {'type': 'single', 'in': 1, 'zones': [1], 'action': 'group'},
    {'type': 'single', 'in': 1, 'zones': [], 'action': 'on'},
    {'type': 'single', 'in': 24, 'zones': [1], 'action': 'on'},
    {'type': 'single', 'in': 1, 'zones': [1, 1], 'action': 'on'},
    {'type': 'single', 'in': 1, 'zones': [True], 'action': 'on'},
])
def test_bad_plc_rows_refused(row):
    with pytest.raises(ValueError):
        HA.validate_plc({'plc1': [row]})


def test_duplicate_and_station_name_refused():
    r = {'type': 'single', 'in': 1, 'zones': [1], 'action': 'on'}
    with pytest.raises(ValueError):
        HA.validate_plc({'plc1': [r, dict(r)]})
    with pytest.raises(ValueError):
        HA.validate_plc({'PLC1': [r]})


def test_full_station_fits_the_blob_limit():
    full = [{'type': t, 'in': b, 'zones': list(range(24)), 'action': 'off' if t == 'long' else 'toggle'}
            for t in ('single', 'double', 'triple', 'long') for b in range(24)]
    body = json.dumps({'links': [], 'station': 'plc2', 'plc': HA.encode_plc(HA.validate_plc({'plc2': full})['plc2'])},
                      separators=(',', ':'))
    assert 72 + len(body) <= HA.TABLE_MAX


def test_blob_is_accepted_by_the_tool(tmp_path):
    pytest.importorskip('cryptography')  # present in the HA container, not on the laptop
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    key = ec.generate_private_key(ec.SECP256R1())
    pem = key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                            serialization.NoEncryption())
    full = [{'type': t, 'in': b, 'zones': list(range(24)), 'action': 'off' if t == 'long' else 'toggle'}
            for t in ('single', 'double', 'triple', 'long') for b in range(24)]
    blob = HA.build_blob(pem, 42, [], 'plc2', full)
    assert len(blob) <= HA.TABLE_MAX
    body = json.loads(blob[72:])
    assert body['station'] == 'plc2' and len(body['plc']) == 96
    assert links_tool.decode_plc(body['plc']) == full
    links_tool.check(dict(body, plc=full))
    assert 'plc' not in json.loads(HA.build_blob(pem, 43, [])[72:])


ST = ['plc1', 'plc2', 'plc3']


def test_wled_rows_valid():
    rows = [{'dir': 'to', 'src': 'plc1', 'type': 'double', 'in': 5, 'dev': 'abc123', 'cmd': 'preset', 'val': 3},
            {'dir': 'to', 'src': 'plc2', 'type': 'single', 'in': 0, 'dev': 'abc123', 'cmd': 'toggle'},
            {'dir': 'from', 'dev': 'abc123', 'btn': 0, 'press': 'short', 'dst': 'plc1', 'zone': 19, 'action': 'toggle'}]
    out = HA.validate_wled(rows, ST)
    assert out[1]['val'] == 0 and out[0]['val'] == 3 and out[2]['zone'] == 19


@pytest.mark.parametrize('bad', [
    {'dir': 'to', 'src': 'plc9', 'type': 'single', 'in': 0, 'dev': 'a', 'cmd': 'on'},
    {'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': 24, 'dev': 'a', 'cmd': 'on'},
    {'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': 0, 'dev': 'a/#', 'cmd': 'on'},
    {'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': 0, 'dev': 'a', 'cmd': 'preset', 'val': 0},
    {'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': True, 'dev': 'a', 'cmd': 'on'},
    {'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': 0, 'dev': 'a', 'cmd': 'effect', 'val': 1.0},
    {'dir': 'from', 'dev': 'a', 'btn': 0, 'press': 'triple', 'dst': 'plc1', 'zone': 0, 'action': 'on'},
    {'dir': 'from', 'dev': 'a', 'btn': 4, 'press': 'short', 'dst': 'plc1', 'zone': 0, 'action': 'on'},
    {'dir': 'from', 'dev': 'a', 'btn': 0, 'press': 'short', 'dst': 'plc1', 'zone': 0, 'action': 'group'},
    {'dir': 'x', 'dev': 'a'}, 'tekst'])
def test_wled_rows_invalid(bad):
    with pytest.raises(ValueError):
        HA.validate_wled([bad], ST)


def test_wled_payload_and_events():
    assert json.loads(HA.wled_payload('toggle', 0)) == {'on': 't'}
    assert json.loads(HA.wled_payload('preset', 4)) == {'on': True, 'ps': 4}
    assert json.loads(HA.wled_payload('effect', 44)) == {'on': True, 'seg': [{'fx': 44}]}
    assert json.loads(HA.wled_payload('cycle', 6)) == {'on': True, 'ps': '1~6~'}
    assert json.loads(HA.wled_payload('cycle', 7, 2)) == {'on': True, 'ps': '2~7~'}
    assert HA.validate_wled([{'dir': 'to', 'src': 'plc1', 'type': 'triple', 'in': 19, 'dev': 'a', 'cmd': 'cycle', 'val': 7,
                              'from': 2}], ['plc1'])[0]['from'] == 2
    with pytest.raises(ValueError):
        HA.validate_wled([{'dir': 'to', 'src': 'plc1', 'type': 'triple', 'in': 19, 'dev': 'a', 'cmd': 'cycle', 'val': 2,
                           'from': 2}], ['plc1'])
    assert HA.validate_wled([{'dir': 'to', 'src': 'plc1', 'type': 'triple', 'in': 19, 'dev': 'a', 'cmd': 'cycle', 'val': 6}],
                            ['plc1'])[0]['val'] == 6
    with pytest.raises(ValueError):
        HA.validate_wled([{'dir': 'to', 'src': 'plc1', 'type': 'triple', 'in': 19, 'dev': 'a', 'cmd': 'cycle', 'val': 1}], ['plc1'])
    prev = {'single': 0, 'double': 1 << 5, 'triple': 0, 'long': 0}
    new = {'single': 1 << 3 | 1 << 23, 'double': 0, 'triple': 0, 'long': 0}
    assert HA.vbit_events(prev, new) == [('single', 3), ('single', 23), ('double', 5)]
    assert HA.wled_name('<?xml version="1.0" ?><vs><ac>0</ac><ds>Lazienka - Pod wanna</ds></vs>') == 'Lazienka - Pod wanna'


def test_vbits_ok_and_zone_expected():
    good = {'single': 1, 'double': 0, 'triple': 0, 'long': (1 << 24) - 1}
    assert HA.vbits_ok(good)
    for bad in ({'single': 1}, dict(good, x=0), dict(good, single=True), dict(good, single=1 << 24),
                dict(good, single=-1), dict(good, single=1.0), [], None):
        assert not HA.vbits_ok(bad)
    assert HA.zone_expected(None, None, 3, 10.0) is None
    assert HA.zone_expected(1 << 3, None, 3, 10.0) is True
    assert HA.zone_expected(1 << 3, (False, 9.0), 3, 10.0) is False      # own OFF 1 s ago wins over old Y
    assert HA.zone_expected(1 << 3, (False, 5.0), 3, 10.0) is True       # after the hold, Y again
    with pytest.raises(ValueError):
        HA.validate_wled([{'dir': 'to', 'src': 'plc1', 'type': 'single', 'in': 0, 'dev': 'abc\n', 'cmd': 'on'}],
                         ['plc1'])


def test_vbit_sources_cover_plc_and_wled():
    src = HA.vbit_sources([], {'plc1': [{'type': 'single', 'in': 5, 'zones': [5], 'action': 'toggle'}]},
                          [{'dir': 'to', 'src': 'plc1', 'type': 'triple', 'in': 19, 'dev': 'a', 'cmd': 'cycle', 'val': 7},
                           {'dir': 'from', 'dev': 'a', 'btn': 0, 'press': 'short', 'dst': 'plc1', 'zone': 1, 'action': 'on'}])
    ent = HA.vbit_entities(src, ['plc1'])
    assert set(ent) == {'homeassistant/switch/fx3u_links/plc1_single_x5/config',
                        'homeassistant/switch/fx3u_links/plc1_triple_x23/config'}
