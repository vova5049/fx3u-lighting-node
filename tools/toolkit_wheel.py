"""Put the pinned, SHA-checked fx3u-toolkit wheel first on sys.path (no installation)."""
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "artifacts/fx3u-toolkit"


def activate():
    manifest = json.loads((ROOT / "manifest.json").read_text(encoding="utf-8"))
    filename = manifest["filename"]
    if Path(filename).name != filename:
        raise ValueError("Artifact filename must be local")
    wheel = ROOT / filename
    if hashlib.sha256(wheel.read_bytes()).hexdigest() != manifest["sha256"]:
        raise ValueError("Toolkit artifact hash mismatch")
    if str(wheel) not in sys.path:
        sys.path.insert(0, str(wheel))
    return wheel
