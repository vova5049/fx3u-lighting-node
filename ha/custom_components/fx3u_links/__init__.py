"""FX3U links editor: signed ESP-NOW links table for fx3u-node.

configuration.yaml:
    fx3u_links:
      stations: [plc1, plc2, plc3]      # node station names (fx3u/<station>/...)
      key: fx3u_links_key.pem           # P-256 table key in the config dir (0600), NOT the release key

Blob (firmware links.c accept_table): "FXL1" | ver u32 LE | sig r||s 64 B | JSON {"links": [...]};
signature = ECDSA P-256 / SHA-256 over "FXL1" | ver | JSON. Published retained to
fx3u/<station>/links/table for every station; the node takes only a higher ver.
WLED (2026-12-03): rows in the HA store only, executed by HA over MQTT (no node, no blob):
  to WLED:   {"dir": "to", "src": st, "type", "in", "dev": "<wled id>", "cmd": toggle|on|off|preset|effect, "val"}
             a change of the virtual lamp (fx3u/<st>/vbits) -> wled/<dev>/api JSON
  from WLED: {"dir": "from", "dev", "btn": 0..3, "press": short|long|double, "dst": st, "zone", "action"}
             wled/<dev>/button/<btn> payload (WLED 0.15 button.cpp) -> fx3u/<dst>/cmd/zone/NN ON|OFF
Schema v3: a station with own PLC rows gets its own
blob with "station" and "plc": [[type 1..4, in, mask, action 0..3, ref], ...]; the node writes them to the PLC.
"""
from __future__ import annotations

import asyncio
import json
import logging
import re
import struct
import time
from pathlib import Path

import voluptuous as vol

from homeassistant.components import mqtt, panel_custom, websocket_api
from homeassistant.components.frontend import add_extra_js_url
from homeassistant.components.http import StaticPathConfig
from homeassistant.core import HomeAssistant, callback
from homeassistant.helpers import config_validation as cv
from homeassistant.helpers.storage import Store

_LOGGER = logging.getLogger(__name__)
DOMAIN = "fx3u_links"
TYPES = ("single", "double", "triple", "long")
ACTIONS = ("follow", "toggle", "on", "off")
MAX_LINKS, TABLE_MAX, NAME_LEN = 64, 4000, 16  # node MQTT buffer 4096 B
PLC_ACTIONS = ("toggle", "on", "off", "group")
PLC_ROWS = 96
MIN_VER = 10  # tables up to ver 10 were signed by the laptop tool (2026-12-02)
STATIC_URL = "/fx3u_links_static"
WLED_CMDS = ("toggle", "on", "off", "preset", "effect", "cycle")  # cycle: next WLED preset from..val, then from again
WLED_PRESS = ("short", "long", "double")
MAX_WLED = 64
_WLED_ID = re.compile(r"[a-z0-9_-]{1,32}")
MAX_WDEV = 32
GAP_S = 10.0  # zones/avail offline longer than this = a real gap (new vbits base)
TOGGLE_HOLD_S = 3.0  # an own ON/OFF counts as the zone state until Y confirms it

CONFIG_SCHEMA = vol.Schema(
    {DOMAIN: vol.Schema({vol.Required("stations"): vol.All(cv.ensure_list, [cv.string]),
                         vol.Optional("key", default="fx3u_links_key.pem"): cv.string})},
    extra=vol.ALLOW_EXTRA,
)


def _name_ok(s: str) -> bool:
    return 0 < len(s) <= NAME_LEN and s.isascii() and all(c.islower() or c.isdigit() or c in "_-" for c in s)


def validate(rows) -> list[dict]:
    """Same rules as firmware parse_table / fl_link_check and tools/links_tool.py check."""
    if not isinstance(rows, list) or len(rows) > MAX_LINKS:
        raise ValueError(f"lista wierszy, najwyżej {MAX_LINKS}")
    out = []
    for i, r in enumerate(rows):
        try:
            row = {"src": str(r["src"]), "type": str(r["type"]), "in": r["in"], "dst": str(r["dst"]),
                   "zone": r["zone"], "action": str(r["action"])}
        except (KeyError, TypeError) as e:
            raise ValueError(f"wiersz {i + 1}: brak pola {e}") from None
        if not (_name_ok(row["src"]) and _name_ok(row["dst"])):
            raise ValueError(f"wiersz {i + 1}: nazwa stacji (a-z 0-9 _ -)")
        for k in ("in", "zone"):
            if not isinstance(row[k], int) or isinstance(row[k], bool) or not 0 <= row[k] <= 23:
                raise ValueError(f"wiersz {i + 1}: {k} 0..23")
        if row["type"] not in TYPES or row["action"] not in ACTIONS:
            raise ValueError(f"wiersz {i + 1}: typ/akcja")
        if row["type"] == "long" and row["action"] not in ("on", "off"):
            raise ValueError(f"wiersz {i + 1}: długie kliknięcie tylko włącz/wyłącz")
        out.append(row)
    return out


def validate_plc(plc) -> dict[str, list[dict]]:
    """Same rules as tools/links_tool.py check_plc and firmware parse_plc / fl_prow_check."""
    if not isinstance(plc, dict):
        raise ValueError("plc: słownik stacja -> wiersze")
    out = {}
    for st, rows in plc.items():
        if not _name_ok(st):
            raise ValueError(f"plc: nazwa stacji {st!r}")
        if not isinstance(rows, list) or len(rows) > PLC_ROWS:
            raise ValueError(f"{st}: najwyżej {PLC_ROWS} wierszy")
        seen, good = set(), []
        for i, r in enumerate(rows):
            w = f"{st} wiersz {i + 1}"
            try:
                t, b, z, a = r["type"], r["in"], r["zones"], r["action"]
            except (KeyError, TypeError) as e:
                raise ValueError(f"{w}: brak pola {e}") from None
            if not isinstance(t, str) or not isinstance(a, str) or t not in TYPES or a not in PLC_ACTIONS:
                raise ValueError(f"{w}: typ/akcja (w PLC bez „jak lampka”)")
            if not isinstance(b, int) or isinstance(b, bool) or not 0 <= b <= 23:
                raise ValueError(f"{w}: przycisk 0..23")
            if not isinstance(z, list) or not z or \
                    not all(isinstance(x, int) and not isinstance(x, bool) and 0 <= x <= 23 for x in z) or \
                    len(set(z)) != len(z):
                raise ValueError(f"{w}: strefy 0..23, co najmniej jedna")
            row = {"type": t, "in": b, "zones": sorted(z), "action": a}
            if a == "group":
                ref = r.get("ref")
                if not isinstance(ref, int) or isinstance(ref, bool) or not 0 <= ref <= 23:
                    raise ValueError(f"{w}: grupa wymaga strefy odniesienia")
                row["ref"] = ref
            if t == "long" and a not in ("on", "off"):
                raise ValueError(f"{w}: długie kliknięcie tylko włącz/wyłącz")
            if (t, b) in seen:
                raise ValueError(f"{w}: drugi wiersz dla tego przycisku i kliknięcia")
            seen.add((t, b))
            good.append(row)
        out[st] = good
    return out


def encode_plc(rows: list[dict]) -> list[list[int]]:
    """Compact rows for the blob: [type 1..4, in, mask, action 0..3, ref]."""
    return [[TYPES.index(r["type"]) + 1, r["in"], sum(1 << z for z in r["zones"]), PLC_ACTIONS.index(r["action"]),
             r.get("ref", 0)] for r in rows]


def _int(v, lo: int, hi: int, what: str) -> int:
    if not isinstance(v, int) or isinstance(v, bool) or not lo <= v <= hi:
        raise ValueError(f"{what}: {lo}..{hi}")
    return v


def validate_wled(rows, stations: list[str]) -> list[dict]:
    """WLED rows (HA only). Strict types: the rows end up in MQTT topics and payloads."""
    if not isinstance(rows, list) or len(rows) > MAX_WLED:
        raise ValueError(f"WLED: lista, najwyżej {MAX_WLED} wierszy")
    out = []
    for i, r in enumerate(rows):
        w = f"WLED wiersz {i + 1}"
        if not isinstance(r, dict) or not isinstance(r.get("dev"), str) or not _WLED_ID.fullmatch(r["dev"]):
            raise ValueError(f"{w}: urządzenie WLED (id z topicu wled/<id>)")
        if r.get("dir") == "to":
            if r.get("src") not in stations or r.get("type") not in TYPES or r.get("cmd") not in WLED_CMDS:
                raise ValueError(f"{w}: stacja/typ/polecenie")
            val = _int(r.get("val", 0), 0, 250, f"{w}: numer presetu/efektu") if r["cmd"] in ("preset", "effect", "cycle") else 0
            if r["cmd"] == "preset" and val < 1:
                raise ValueError(f"{w}: preset 1..250")
            first = _int(r.get("from", 1), 1, 249, f"{w}: początek cyklu") if r["cmd"] == "cycle" else 1
            if r["cmd"] == "cycle" and val <= first:
                raise ValueError(f"{w}: cykl presetów od..do, do > od")
            out.append({"dir": "to", "src": r["src"], "type": r["type"], "in": _int(r.get("in"), 0, 23, f"{w}: przycisk"),
                        "dev": r["dev"], "cmd": r["cmd"], "val": val, **({"from": first} if r["cmd"] == "cycle" else {})})
        elif r.get("dir") == "from":
            if r.get("dst") not in stations or r.get("press") not in WLED_PRESS or r.get("action") not in ("toggle", "on", "off"):
                raise ValueError(f"{w}: stacja/naciśnięcie/akcja")
            out.append({"dir": "from", "dev": r["dev"], "btn": _int(r.get("btn", 0), 0, 3, f"{w}: przycisk WLED"),
                        "press": r["press"], "dst": r["dst"], "zone": _int(r.get("zone"), 0, 23, f"{w}: strefa"),
                        "action": r["action"]})
        else:
            raise ValueError(f"{w}: kierunek")
    return out


def wled_payload(cmd: str, val: int, first: int = 1) -> str:
    """JSON for wled/<dev>/api (WLED JSON API over MQTT)."""
    return json.dumps({"toggle": {"on": "t"}, "on": {"on": True}, "off": {"on": False},
                       "preset": {"on": True, "ps": val}, "effect": {"on": True, "seg": [{"fx": val}]},
                       "cycle": {"on": True, "ps": f"{first}~{val}~"}}[cmd],
                      separators=(",", ":"))


def vbits_ok(v) -> bool:
    """exactly four 24-bit integer masks, nothing else becomes a base."""
    return isinstance(v, dict) and set(v) == set(TYPES) and all(
        isinstance(v[t], int) and not isinstance(v[t], bool) and 0 <= v[t] < 1 << 24 for t in TYPES)


def zone_expected(y: int | None, pend: tuple[bool, float] | None, zone: int, now: float) -> bool | None:
    """the state a toggle starts from — an own recent command, else the reported Y, else unknown."""
    if pend is not None and now - pend[1] < TOGGLE_HOLD_S:
        return pend[0]
    return None if y is None else bool(y >> zone & 1)


def vbit_events(prev: dict, new: dict) -> list[tuple[str, int]]:
    """(type, input) for every virtual lamp that changed between two fx3u/<st>/vbits messages."""
    out = []
    for t in TYPES:
        d = (int(prev.get(t, 0)) ^ int(new.get(t, 0))) & 0xFFFFFF
        out += [(t, i) for i in range(24) if d >> i & 1]
    return out


def wled_name(xml: str) -> str | None:
    m = re.search(r"<ds>([^<]{1,64})</ds>", xml)
    return m.group(1) if m else None


TYPE_PL = {"single": "pojedyncze", "double": "podwójne", "triple": "potrójne", "long": "długie"}


def vbit_sources(links: list[dict], plc: dict, wled: list[dict]) -> list[dict]:
    """Source bits (src, type, in) of every row kind: cross-station links, the PLC tables, FX3U -> WLED."""
    out = [{"src": r["src"], "type": r["type"], "in": r["in"]} for r in links]
    out += [{"src": st, "type": r["type"], "in": r["in"]} for st, rows in plc.items() for r in rows]
    out += [{"src": r["src"], "type": r["type"], "in": r["in"]} for r in wled if r.get("dir") == "to"]
    return out


def vbit_entities(rows: list[dict], stations: list[str]) -> dict[str, str]:
    """Discovery topic -> config JSON for every source bit (src, type, in) used by the table: a switch
    whose state is the virtual lamp and whose command toggles it in the PLC (D88..D95 mailbox)."""
    out = {}
    for r in rows:
        src, typ, i = r["src"], r["type"], r["in"]
        if src not in stations:
            continue
        x = "%o" % i
        key = f"{src}_{typ}_x{x}"
        cfg = {
            "name": f"X{x} {TYPE_PL[typ]}",
            "uniq_id": f"fx3u_links_v_{key}",
            "default_entity_id": f"switch.fx3u_{key}",
            "cmd_t": f"fx3u/{src}/cmd/vbit/{TYPES.index(typ) + 1}/{i:02d}",
            "pl_on": "TOGGLE", "pl_off": "TOGGLE", "stat_on": "ON", "stat_off": "OFF",
            "stat_t": f"fx3u/{src}/vbits",
            "val_tpl": "{{ 'ON' if (value_json.%s | int(0) // %d) %% 2 == 1 else 'OFF' }}" % (typ, 1 << i),
            "avty_t": f"fx3u/{src}/zones/avail",
            "icon": "mdi:alpha-v-circle-outline",
            "dev": {"ids": [f"fx3u_links_{src}"], "name": f"{src.upper()} lampki wirtualne",
                    "mf": "fx3u-lighting-node", "mdl": "wirtualna przestrzeń M"},
        }
        out[f"homeassistant/switch/fx3u_links/{key}/config"] = json.dumps(cfg, ensure_ascii=False)
    return out


def build_blob(key_pem: bytes, ver: int, rows: list[dict], station: str | None = None,
               plc: list[dict] | None = None) -> bytes:
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, utils

    key = serialization.load_pem_private_key(key_pem, None)
    if not isinstance(key, ec.EllipticCurvePrivateKey) or key.curve.name != "secp256r1":
        raise ValueError("klucz tabel: wymagany P-256")
    doc = {"links": rows}
    if station is not None:
        doc.update(station=station, plc=encode_plc(plc or []))
    body = json.dumps(doc, separators=(",", ":"), ensure_ascii=True).encode()
    head = b"FXL1" + struct.pack("<I", ver)
    r, s = utils.decode_dss_signature(key.sign(head + body, ec.ECDSA(hashes.SHA256())))
    blob = head + r.to_bytes(32, "big") + s.to_bytes(32, "big") + body
    if len(blob) > TABLE_MAX:
        raise ValueError(f"tabela za duża ({len(blob)} B > {TABLE_MAX})")
    return blob


async def async_setup(hass: HomeAssistant, config: dict) -> bool:
    conf = config[DOMAIN]
    key_path = Path(hass.config.path(conf["key"]))
    store = Store(hass, 1, DOMAIN)
    save_lock = asyncio.Lock()
    data = await store.async_load() or {}
    state = {"ver": max(int(data.get("ver", MIN_VER)), MIN_VER), "links": data.get("links", []),
             "plc": data.get("plc", {}), "stations": conf["stations"], "results": {},
             "wled": data.get("wled", []), "wdev": {}, "vb": {}, "y": {}, "zpend": {}, "avail": {}, "off_at": {}}

    def _doc() -> dict:
        return {"ver": state["ver"], "links": state["links"], "plc": state["plc"], "vtopics": state["vtopics"],
                "wled": state["wled"]}

    @callback
    def _result(msg) -> None:
        st = msg.topic.split("/")[1]
        if st not in state["stations"]:  # only known stations, short text
            return
        text = msg.payload if isinstance(msg.payload, str) else msg.payload.decode(errors="replace")
        state["results"][st] = text[:64]

    await mqtt.async_subscribe(hass, "fx3u/+/links/result", _result, qos=1)

    # --- WLED (HA executes these rows) ---
    def _payload(msg) -> str:
        return msg.payload if isinstance(msg.payload, str) else msg.payload.decode(errors="replace")

    @callback
    def _vbits(msg) -> None:
        st = msg.topic.split("/")[1]
        if st not in state["stations"]:
            return
        try:
            new = json.loads(_payload(msg))
        except ValueError:
            return
        if not vbits_ok(new):
            return
        ev = vbit_events(state["vb"][st], new) if st in state["vb"] and not msg.retain else []
        state["vb"][st] = new  # the first message after a gap (retained or republished) is only the base
        for t, i in ev:
            for r in state["wled"]:
                if r["dir"] == "to" and r["src"] == st and r["type"] == t and r["in"] == i:
                    hass.async_create_task(mqtt.async_publish(hass, f"wled/{r['dev']}/api",
                                                              wled_payload(r["cmd"], r["val"], r.get("from", 1)), qos=0))

    @callback
    def _fstate(msg) -> None:
        st = msg.topic.split("/")[1]
        try:
            y = json.loads(_payload(msg)).get("y")
        except (ValueError, AttributeError):
            return
        if st in state["stations"] and isinstance(y, int) and not isinstance(y, bool) and not msg.retain:
            state["y"][st] = y  # only a live report, never a retained one from before a gap

    @callback
    def _avail(msg) -> None:
        """the node republishes vbits after every gap — that message is a new base, not a click."""
        st = msg.topic.split("/")[1]
        if st not in state["stations"]:
            return
        on = _payload(msg).strip() == "online"
        state["avail"][st] = on
        now = time.monotonic()
        if not on:
            state["off_at"][st] = now
            return
        off = state["off_at"].pop(st, None)
        # a gap of over GAP_S: the republished vbits are a new base; short node blips (< 1 s, seen
        # 2026-12-03) keep it, or every blip would swallow the next click. Retained at HA start comes in
        # any order with the retained vbits base, so it never clears it.
        if not msg.retain and off is not None and now - off > GAP_S:
            state["vb"].pop(st, None)
            state["y"].pop(st, None)

    @callback
    def _wbtn(msg) -> None:
        if msg.retain:  # an old stored message is not a press
            return
        _, dev, _, b = msg.topic.split("/")
        press = _payload(msg).strip()
        for r in state["wled"]:
            if r["dir"] != "from" or r["dev"] != dev or str(r["btn"]) != b or r["press"] != press:
                continue
            off = state["off_at"].get(r["dst"])
            if not state["avail"].get(r["dst"]) and (off is None or time.monotonic() - off > GAP_S):
                _LOGGER.warning("WLED %s: strefy %s niedostępne, pomijam", dev, r["dst"])
                continue
            on = r["action"] == "on"
            key = (r["dst"], r["zone"])
            if r["action"] == "toggle":
                cur = zone_expected(state["y"].get(r["dst"]), state["zpend"].get(key), r["zone"], time.monotonic())
                if cur is None:
                    _LOGGER.warning("WLED %s: stan stref %s nieznany, pomijam przełączenie", dev, r["dst"])
                    continue
                on = not cur
            state["zpend"][key] = (on, time.monotonic())
            hass.async_create_task(mqtt.async_publish(
                hass, f"fx3u/{r['dst']}/cmd/zone/{r['zone']:02d}", "ON" if on else "OFF", qos=1))

    @callback
    def _wdev(msg) -> None:
        parts = msg.topic.split("/")
        dev = parts[1]
        if not _WLED_ID.fullmatch(dev) or (dev not in state["wdev"] and len(state["wdev"]) >= MAX_WDEV):
            return  # a bounded list
        d = state["wdev"].setdefault(dev, {"online": False, "name": dev})
        if parts[2] == "status":
            d["online"] = _payload(msg).strip() == "online"
        else:
            d["name"] = wled_name(_payload(msg)) or d["name"]

    await mqtt.async_subscribe(hass, "fx3u/+/vbits", _vbits, qos=1)
    await mqtt.async_subscribe(hass, "fx3u/+/state", _fstate, qos=0)
    await mqtt.async_subscribe(hass, "fx3u/+/zones/avail", _avail, qos=1)

    @callback
    def _mqtt_conn(connected: bool) -> None:
        """after HA's own MQTT gap every base is old."""
        state["vb"].clear()
        state["y"].clear()

    mqtt.async_subscribe_connection_status(hass, _mqtt_conn)
    await mqtt.async_subscribe(hass, "wled/+/button/+", _wbtn, qos=0)
    await mqtt.async_subscribe(hass, "wled/+/status", _wdev, qos=0)
    await mqtt.async_subscribe(hass, "wled/+/v", _wdev, qos=0)

    async def _sync_vbits() -> None:
        """Entities for the bits the table uses: new ones published, unused ones removed."""
        want = vbit_entities(vbit_sources(state["links"], state["plc"], state["wled"]), state["stations"])
        for topic in set(state["vtopics"]) - set(want):
            await mqtt.async_publish(hass, topic, "", qos=1, retain=True)
        for topic, cfg in want.items():
            await mqtt.async_publish(hass, topic, cfg, qos=1, retain=True)
        state["vtopics"] = sorted(want)
        await store.async_save(_doc())

    state["vtopics"] = data.get("vtopics", [])
    await _sync_vbits()

    @websocket_api.websocket_command({vol.Required("type"): f"{DOMAIN}/get"})
    @websocket_api.require_admin
    @callback
    def ws_get(hass, connection, msg):
        connection.send_result(msg["id"], {k: state[k] for k in ("ver", "links", "plc", "stations", "results",
                                                                 "wled", "wdev")})

    @websocket_api.websocket_command({vol.Required("type"): f"{DOMAIN}/save_wled", vol.Required("wled"): list})
    @websocket_api.require_admin
    @websocket_api.async_response
    async def ws_save_wled(hass, connection, msg):
        async with save_lock:
            try:
                rows = validate_wled(msg["wled"], state["stations"])
            except ValueError as e:
                connection.send_error(msg["id"], "invalid", str(e))
                return
            await store.async_save({**_doc(), "wled": rows})  # stored first, active after
            state["wled"] = rows
            await _sync_vbits()  # FX3U -> WLED rows use lamp switches too
        _LOGGER.info("WLED rows: %d", len(rows))
        connection.send_result(msg["id"], {"n": len(rows)})

    @websocket_api.websocket_command({vol.Required("type"): f"{DOMAIN}/save", vol.Required("links"): list,
                                      vol.Optional("plc"): dict})
    @websocket_api.require_admin
    @websocket_api.async_response
    async def ws_save(hass, connection, msg):
        async with save_lock:  # one save at a time, one version per table
            try:
                rows = validate(msg["links"])
                plc = validate_plc(msg.get("plc", state["plc"]))
                for r in rows:  # own station rows of a PLC with a table belong to "plc"
                    if r["src"] == r["dst"] and r["src"] in plc:
                        raise ValueError(f"{r['src']}: wiersz lokalny — użyj zakładki Przyciski (PLC)")
                key_pem = await hass.async_add_executor_job(key_path.read_bytes)
                ver = state["ver"] + 1
                blobs = {}
                for st in state["stations"]:
                    blobs[st] = await hass.async_add_executor_job(
                        build_blob, key_pem, ver, rows, st if st in plc else None, plc.get(st))
            except (ValueError, OSError) as e:
                connection.send_error(msg["id"], "invalid", str(e))
                return
            # the version is stored before any node can see it: a crash never reuses a number
            state["ver"], state["links"], state["plc"] = ver, rows, plc
            await store.async_save(_doc())
            state["results"] = {}
            for st, blob in blobs.items():
                await mqtt.async_publish(hass, f"fx3u/{st}/links/table", blob, qos=1, retain=True)
            await _sync_vbits()
        size = max(len(b) for b in blobs.values()) if blobs else 0
        _LOGGER.info("links table ver %s: %d rows, plc %s, %d B -> %s", ver, len(rows),
                     {k: len(v) for k, v in plc.items()}, size, state["stations"])
        connection.send_result(msg["id"], {"ver": ver, "bytes": size})

    websocket_api.async_register_command(hass, ws_get)
    websocket_api.async_register_command(hass, ws_save)
    websocket_api.async_register_command(hass, ws_save_wled)
    await hass.http.async_register_static_paths(
        [StaticPathConfig(STATIC_URL, str(Path(__file__).parent / "www"), cache_headers=False)])
    add_extra_js_url(hass, f"{STATIC_URL}/fx3u-plc-card.js?v=9")  # Lovelace card for the PLC views
    await panel_custom.async_register_panel(
        hass, webcomponent_name="fx3u-links-panel", frontend_url_path="fx3u-powiazania",
        sidebar_title="Powiązania", sidebar_icon="mdi:link-variant",
        module_url=f"{STATIC_URL}/fx3u-links-panel.js?v=8", require_admin=True)
    return True
