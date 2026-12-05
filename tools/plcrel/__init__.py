"""Wydanie programu PLC (release.py) i porównanie programów (diff.py). Publiczne; źródło: CSV generatora.

`ReleaseError` to ta sama klasa co `fxmqtt.MqttToolError` (jedna klasa błędu narzędzi PC).
"""
from fxmqtt import MqttToolError as ReleaseError  # noqa: F401
