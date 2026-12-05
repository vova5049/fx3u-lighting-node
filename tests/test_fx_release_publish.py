"""fx_release --publish: plik wydania wysyłany bez hasła w argumentach procesu."""
import subprocess
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
import fx_release  # noqa: E402


def test_publish_file_sends_exact_bytes(tmp_path, capsys):
    f = tmp_path / 'r.bin'
    f.write_bytes(b'FXN1\x00\x01')
    sent = []
    fx_release.publish_file('fx3u/plc2/program/release', f, None, publish=lambda t, d: sent.append((t, d)))
    assert sent == [('fx3u/plc2/program/release', b'FXN1\x00\x01')]
    assert 'published retained' in capsys.readouterr().out


def test_no_mqtt_args_option_and_no_mosquitto_pub():
    src = (TOOLS / 'fx_release.py').read_text()
    assert 'mosquitto_pub' not in src.replace('mosquitto_pub not', '')
    for cmd in ('make', 'firmware'):
        r = subprocess.run([sys.executable, str(TOOLS / 'fx_release.py'), cmd, '--help'], capture_output=True, text=True)
        assert '--mqtt-env' in r.stdout and '--mqtt-args' not in r.stdout


def test_firmware_publish_needs_ota_env(tmp_path):
    import pytest
    f = tmp_path / 'fw.rel'
    f.write_bytes(b'x')
    with pytest.raises(SystemExit, match='mqtt-env'):
        fx_release.publish_file('fx3u/plc1/firmware/release', f, None)
