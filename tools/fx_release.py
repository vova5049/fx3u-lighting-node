#!/usr/bin/env python3
"""Signed program releases for fx3u-node.

    fx_release.py keygen                      # private key outside the repo, public key into firmware
    fx_release.py make --station plc2 --layout observed_16k --seq 7 --version "v7 klatka" \\
        --base base.bin --image new.bin --out release.bin [--publish fx3u/plc2/program/release]
    fx_release.py fixture --out DIR/fixture    # throw-away key, for host tests
    fx_release.py --self-test

The image is checked with the pinned toolkit decoder before signing (the ESP has no decoder).
Signing uses the openssl CLI (ECDSA P-256, SHA-256); the signature is stored raw as r||s.
Nothing is sent to a PLC. --publish sends the file retained (QoS 1), credentials from a 0600 env file.
"""
import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
KEY_DIR = Path(os.environ.get('FX3U_NODE_KEY_DIR', Path.home() / '.config/fx3u-node'))
PUB_OUT = REPO / 'firmware/fx3u-node/keys/release_pub.bin'
LAYOUTS = {'legacy_6096': (1, 6096), 'observed_16k': (2, 32000)}
HEADER_LEN, SIG_LEN = 128, 64


def run(cmd, data=None):
    return subprocess.run(cmd, input=data, capture_output=True, check=True).stdout


def der_to_raw(der):
    """ECDSA-Sig-Value ::= SEQUENCE { r INTEGER, s INTEGER } -> 64 bytes r||s."""
    if der[0] != 0x30:
        raise ValueError('not a DER sequence')
    i = 2 if der[1] < 0x80 else 2 + (der[1] & 0x7F)
    out = b''
    for _ in range(2):
        if der[i] != 0x02:
            raise ValueError('not a DER integer')
        n = der[i + 1]
        value = der[i + 2:i + 2 + n].lstrip(b'\0')
        if len(value) > 32:
            raise ValueError('integer too long')
        out += value.rjust(32, b'\0')
        i += 2 + n
    return out


def public_raw(key_path):
    der = run(['openssl', 'ec', '-in', str(key_path), '-pubout', '-outform', 'DER'])
    point = der[-65:]
    if point[0] != 4:
        raise ValueError('expected an uncompressed P-256 point')
    return point


def keygen(key_path, pub_path, force=False):
    key_path = Path(key_path)
    if key_path.exists() and not force:
        raise SystemExit(f'{key_path} exists; refusing to overwrite')
    key_path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    old = os.umask(0o077)
    try:
        run(['openssl', 'ecparam', '-name', 'prime256v1', '-genkey', '-noout', '-out', str(key_path)])
    finally:
        os.umask(old)
    os.chmod(key_path, 0o600)
    pub = public_raw(key_path)
    Path(pub_path).parent.mkdir(parents=True, exist_ok=True)
    Path(pub_path).write_bytes(pub)
    return pub


def header(station, layout, seq, size, base_sha, image_sha, version):
    st = station.encode('ascii')
    ver = version.encode('utf-8')
    if not st or len(st) > 16 or b'\0' in st:
        raise ValueError('station: 1..16 ASCII characters')
    if len(ver) > 32:
        raise ValueError('version: at most 32 bytes UTF-8')
    if not 0 < seq < 2**32:
        raise ValueError('seq must be 1..2^32-1')
    h = (b'FXN1' + st.ljust(16, b'\0') + bytes([layout, 0, 0, 0]) + struct.pack('<II', seq, size)
         + base_sha + image_sha + ver.ljust(32, b'\0'))
    assert len(h) == HEADER_LEN
    return h


def sign(key_path, data):
    der = run(['openssl', 'dgst', '-sha256', '-sign', str(key_path)], data)
    return der_to_raw(der)


def verify(pub, data, raw):
    """Independent check through openssl (raw r||s -> DER)."""
    def integer(v):
        v = v.lstrip(b'\0') or b'\0'
        if v[0] & 0x80:
            v = b'\0' + v
        return bytes([2, len(v)]) + v
    body = integer(raw[:32]) + integer(raw[32:])
    der = bytes([0x30, len(body)]) + body
    spki = bytes.fromhex('3059301306072a8648ce3d020106082a8648ce3d030107034200') + pub
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / 'pub.der').write_bytes(spki)
        (Path(tmp) / 'sig.der').write_bytes(der)
        proc = subprocess.run(['openssl', 'dgst', '-sha256', '-keyform', 'DER', '-verify',
                               str(Path(tmp) / 'pub.der'), '-signature', str(Path(tmp) / 'sig.der')],
                              input=data, capture_output=True)
        return proc.returncode == 0


def check_image(image, layout_name, skip_decoder=False):
    size = LAYOUTS[layout_name][1]
    if len(image) != size:
        raise SystemExit(f'image has {len(image)} B, layout {layout_name} needs {size} B')
    if skip_decoder:
        return
    sys.path.insert(0, str(REPO / 'tools'))
    import toolkit_wheel
    toolkit_wheel.activate()
    if layout_name == 'legacy_6096':
        from fx3u.bytecode import disassemble
    else:
        from fx3u.experimental_codec import disassemble
    disassemble(image)  # raises on an image the toolkit cannot decode


def build_release(key_path, station, layout_name, seq, version, base, image):
    layout, size = LAYOUTS[layout_name]
    if len(base) != size:
        raise SystemExit(f'base has {len(base)} B, layout {layout_name} needs {size} B')
    h = header(station, layout, seq, size, hashlib.sha256(base).digest(),
               hashlib.sha256(image).digest(), version)
    return h + sign(key_path, h) + image



def publish_file(topic: str, path: Path, env: str | None, publish=None) -> None:
    """Retained QoS 1 publish of a release file; credentials only from a 0600 env file.

    No password in process arguments. MQTT 5 PUBACK: a publish the ACL refuses is an error (gxw.mqtt); the node
    side (update/state, fw/state) still shows whether the node took the release.
    """
    if publish is None:
        if '/firmware/release' in topic and not env:
            # the default PC account may not write firmware/release (ACL);
            raise SystemExit('firmware/release: podaj --mqtt-env konta OTA (zwykle tools/fx_node_ota.sh)')
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import fxmqtt as gm
        env_path = Path(env).expanduser() if env else None
        def publish(t, data):
            gm.publish_retained(t, data, creds_fn=lambda: gm.creds(env_path))
    publish(topic, Path(path).read_bytes())
    print(f'published retained to {topic} (sprawdź stan węzła: update/state albo fw/state)')


def cmd_make(args):
    key = Path(args.key or KEY_DIR / 'release-key.pem')
    base, image = Path(args.base).read_bytes(), Path(args.image).read_bytes()
    check_image(image, args.layout, args.skip_decoder)
    blob = build_release(key, args.station, args.layout, args.seq, args.version, base, image)
    if not verify(public_raw(key), blob[:HEADER_LEN], blob[HEADER_LEN:HEADER_LEN + SIG_LEN]):
        raise SystemExit('signature self-check failed')
    out = Path(args.out)
    out.write_bytes(blob)
    print(f'{out}: {len(blob)} B station={args.station} seq={args.seq} '
          f'base={hashlib.sha256(base).hexdigest()[:12]} image={hashlib.sha256(image).hexdigest()[:12]}')
    if args.publish:
        publish_file(args.publish, out, args.mqtt_env)


FXF_MAX_IMAGE = 0x1D0000  # ota_0 / ota_1 (firmware/fx3u-node/partitions.csv)
FXF_FLAGS = {'CONFIG_FX3U_TX_WIRED': 1, 'CONFIG_FX3U_WRITE_ENABLE': 2, 'CONFIG_FX3U_BAUD_SWITCH': 4,
             'CONFIG_FX3U_CLOCK_SET': 8}


def firmware_flags(sdkconfig_text):
    f = 0
    for line in sdkconfig_text.splitlines():
        k, _, v = line.partition('=')
        if v.strip() == 'y' and k in FXF_FLAGS:
            f |= FXF_FLAGS[k]
    return f


def firmware_header(station, flags, seq, image, version):
    """D21: FXF1 header (fxmanifest.h). A write build is never released by OTA (D20)."""
    st = station.encode('ascii')
    ver = version.encode('utf-8')
    if not st or len(st) > 16 or b'\0' in st:
        raise ValueError('station: 1..16 ASCII characters or "*"')
    if not 1 <= len(ver) <= 32 or not all(c in b'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-'
                                          for c in ver):
        raise ValueError('version: 1..32 characters [A-Za-z0-9._-]')
    if not 0 < seq < 2**32:
        raise ValueError('seq must be 1..2^32-1')
    if flags & ~15:  # firmware fxm_parse_firmware: only TX|WRITE|BAUD|CLOCK (owner 2026-12-02: WRITE allowed)
        raise ValueError('flags: unknown bits')
    if not 1024 <= len(image) <= FXF_MAX_IMAGE or image[0] != 0xE9:
        raise ValueError('image: not an ESP app image or wrong size')
    h = (b'FXF1' + st.ljust(16, b'\0') + bytes([flags, 0, 0, 0]) + struct.pack('<II', seq, len(image))
         + hashlib.sha256(image).digest() + b'fx3u_node'.ljust(32, b'\0') + ver.ljust(32, b'\0'))
    assert len(h) == HEADER_LEN
    return h


def build_firmware_release(key_path, station, flags, seq, version, image, url):
    u = url.encode('ascii')
    if not 8 <= len(u) <= 200 or not u.startswith(b'http://') \
            or any(c < 0x21 or c > 0x7E or c in b'"\\' for c in u):
        raise ValueError('url: 8..200 printable ASCII, http:// (the node has no CA bundle)')
    h = firmware_header(station, flags, seq, image, version)
    return h + sign(key_path, h) + u


def cmd_firmware(args):
    key = Path(args.key or KEY_DIR / 'release-key.pem')
    build = Path(args.build)
    image = (build / 'fx3u_node.bin').read_bytes()
    flags = firmware_flags((build / 'sdkconfig').read_text())
    version = args.version or (build / 'BUILD_ID').read_text().split(':')[-1].strip()
    blob = build_firmware_release(key, args.station, flags, args.seq, version, image, args.url)
    if not verify(public_raw(key), blob[:HEADER_LEN], blob[HEADER_LEN:HEADER_LEN + SIG_LEN]):
        raise SystemExit('signature self-check failed')
    out = Path(args.out)
    out.write_bytes(blob)
    print(f'{out}: {len(blob)} B station={args.station} seq={args.seq} flags={flags} version={version} '
          f'image={len(image)} B sha={hashlib.sha256(image).hexdigest()[:12]}; serve the image at {args.url}')
    if args.publish:
        publish_file(args.publish, out, args.mqtt_env)


def cmd_fixture(args):
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        key = Path(tmp) / 'k.pem'
        pub = keygen(key, Path(tmp) / 'p.bin')
        base = bytes((i * 13) & 0xFF for i in range(6096))
        image = bytes(b ^ (1 if i == 300 else 0) for i, b in enumerate(base))
        blob = build_release(key, 'fixture', 'legacy_6096', 1, 'fixture', base, image)
    Path(str(out) + '.bin').write_bytes(blob)
    Path(str(out) + '.pub').write_bytes(pub)


def self_test():
    with tempfile.TemporaryDirectory() as tmp:
        key = Path(tmp) / 'k.pem'
        pub = keygen(key, Path(tmp) / 'p.bin')
        base = os.urandom(6096)
        image = bytearray(base)
        image[1000] ^= 0xFF
        blob = build_release(key, 'plc1', 'legacy_6096', 3, 'v3 łazienka', base, bytes(image))
        assert len(blob) == HEADER_LEN + SIG_LEN + 6096
        assert blob[:4] == b'FXN1' and blob[20] == 1
        assert struct.unpack_from('<II', blob, 24) == (3, 6096)
        assert blob[32:64] == hashlib.sha256(base).digest()
        assert blob[64:96] == hashlib.sha256(bytes(image)).digest()
        assert verify(pub, blob[:HEADER_LEN], blob[HEADER_LEN:HEADER_LEN + SIG_LEN])
        tampered = bytearray(blob[:HEADER_LEN])
        tampered[24] ^= 1
        assert not verify(pub, bytes(tampered), blob[HEADER_LEN:HEADER_LEN + SIG_LEN])
        for bad in ('', 'x' * 17):
            try:
                header(bad, 1, 1, 6096, b'\0' * 32, b'\0' * 32, '')
            except ValueError:
                pass
            else:
                raise AssertionError('station check')
        img = b'\xe9' + os.urandom(4095)
        fw = build_firmware_release(key, '*', 4, 9, 'b1', img, 'http://192.0.2.1/fw.bin')
        assert fw[:4] == b'FXF1' and fw[20] == 4 and struct.unpack_from('<II', fw, 24) == (9, 4096)
        assert fw[32:64] == hashlib.sha256(img).digest() and fw[64:73] == b'fx3u_node'
        assert verify(pub, fw[:HEADER_LEN], fw[HEADER_LEN:HEADER_LEN + SIG_LEN])
        assert fw[HEADER_LEN + SIG_LEN:] == b'http://192.0.2.1/fw.bin'
        assert firmware_flags('CONFIG_FX3U_TX_WIRED=y\nCONFIG_FX3U_BAUD_SWITCH=y\n# x\n') == 5
        for bad in (dict(flags=16), dict(url='ftp://x/y.bin'), dict(url='https://h/f.bin'), dict(image=b'\0' * 4096)):
            a = dict(flags=0, url='http://h/f.bin', image=img) | bad
            try:
                build_firmware_release(key, 'plc1', a['flags'], 1, 'v', a['image'], a['url'])
            except ValueError:
                pass
            else:
                raise AssertionError(f'firmware check {bad}')
        assert der_to_raw(bytes.fromhex('3006020101020102')) == b'\0' * 31 + b'\1' + b'\0' * 31 + b'\2'
    print('fx_release self-test: PASS')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--self-test', action='store_true')
    sub = ap.add_subparsers(dest='cmd')
    k = sub.add_parser('keygen')
    k.add_argument('--key', default=str(KEY_DIR / 'release-key.pem'))
    k.add_argument('--pub', default=str(PUB_OUT))
    k.add_argument('--force', action='store_true')
    m = sub.add_parser('make')
    m.add_argument('--key')
    m.add_argument('--station', required=True)
    m.add_argument('--layout', choices=sorted(LAYOUTS), required=True)
    m.add_argument('--seq', type=int, required=True)
    m.add_argument('--version', required=True)
    m.add_argument('--base', required=True, help='image currently in the PLC (read with the toolkit)')
    m.add_argument('--image', required=True)
    m.add_argument('--out', required=True)
    m.add_argument('--skip-decoder', action='store_true', help='tests only')
    m.add_argument('--publish', help='MQTT topic, e.g. fx3u/plc2/program/release')
    m.add_argument('--mqtt-env', help='MQTT env file (mqtt_user=, mqtt_pass=; 0600); default ~/.config/fx3u-node/mqtt-broker-host.env')
    w = sub.add_parser('firmware', help='D21: signed OTA release of the ESP firmware')
    w.add_argument('--key')
    w.add_argument('--build', default=str(Path(__file__).resolve().parent.parent / 'firmware/fx3u-node/build'))
    w.add_argument('--station', default='*')
    w.add_argument('--seq', type=int, required=True)
    w.add_argument('--version', help='default: build/BUILD_ID')
    w.add_argument('--url', required=True, help='HTTP(S) URL where the ESP downloads fx3u_node.bin')
    w.add_argument('--out', required=True)
    w.add_argument('--publish', help='MQTT topic, e.g. fx3u/plc1/firmware/release')
    w.add_argument('--mqtt-env', help='MQTT env file of an account allowed to write firmware/release (normally tools/fx_node_ota.sh)')
    f = sub.add_parser('fixture')
    f.add_argument('--out', required=True)
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if args.cmd == 'keygen':
        pub = keygen(args.key, args.pub, args.force)
        print(f'private key: {args.key} (0600, keep outside the repo); public key: {args.pub} ({pub.hex()[:16]}...)')
    elif args.cmd == 'make':
        cmd_make(args)
    elif args.cmd == 'firmware':
        cmd_firmware(args)
    elif args.cmd == 'fixture':
        cmd_fixture(args)
    else:
        ap.print_help()


if __name__ == '__main__':
    main()
