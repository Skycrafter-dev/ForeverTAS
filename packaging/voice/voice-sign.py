#!/usr/bin/env python3
"""Sign the voice module index (docs/VOICE_MODULES.md). Standard library only.

  voice-sign.py keygen KEYFILE            new Ed25519 key; prints the public key (base64, 32 bytes): commit
                                          that line as packaging/voice/voice-index.pub (the app builds it in)
  voice-sign.py public KEYFILE            prints the public key of KEYFILE
  voice-sign.py sign KEYFILE INDEX [LAST] writes INDEX.sig: base64 of the 64-byte signature over INDEX's exact bytes;
                                          with LAST (the index published before), refuses a serial not above LAST's
  voice-sign.py verify PUBKEY INDEX       checks INDEX.sig against PUBKEY (base64); exit 0 = good
  voice-sign.py check-index INDEX         checks the index's shape (schema, serial, entries)

KEYFILE holds the 32-byte secret seed, base64, and never leaves the signing computer.
Ed25519 as in RFC 8032 section 5.1 (pure Python; fast enough for one signature).
"""
import base64, hashlib, json, os, re, sys

p = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
d = -121665 * pow(121666, p - 2, p) % p
SQRT_M1 = pow(2, (p - 1) // 4, p)


def _add(P, Q):
    A, B = (P[1] - P[0]) * (Q[1] - Q[0]) % p, (P[1] + P[0]) * (Q[1] + Q[0]) % p
    C, D = 2 * P[3] * Q[3] * d % p, 2 * P[2] * Q[2] % p
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % p, G * H % p, F * G % p, E * H % p)


def _mul(s, P):
    Q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            Q = _add(Q, P)
        P = _add(P, P)
        s >>= 1
    return Q


def _equal(P, Q):
    return (P[0] * Q[2] - Q[0] * P[2]) % p == 0 and (P[1] * Q[2] - Q[1] * P[2]) % p == 0


def _recover_x(y, sign):
    if y >= p:
        return None
    x2 = (y * y - 1) * pow(d * y * y + 1, p - 2, p)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (p + 3) // 8, p)
    if (x * x - x2) % p != 0:
        x = x * SQRT_M1 % p
    if (x * x - x2) % p != 0:
        return None
    if (x & 1) != sign:
        x = p - x
    return x


gy = 4 * pow(5, p - 2, p) % p
gx = _recover_x(gy, 0)
G = (gx, gy, 1, gx * gy % p)


def _compress(P):
    zinv = pow(P[2], p - 2, p)
    x, y = P[0] * zinv % p, P[1] * zinv % p
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _decompress(s):
    if len(s) != 32:
        return None
    y = int.from_bytes(s, "little")
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    return None if x is None else (x, y, 1, x * y % p)


def _sha512_int(b):
    return int.from_bytes(hashlib.sha512(b).digest(), "little")


def _expand(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    a, _ = _expand(seed)
    return _compress(_mul(a, G))


def sign(seed, msg):
    a, prefix = _expand(seed)
    A = _compress(_mul(a, G))
    r = _sha512_int(prefix + msg) % L
    R = _compress(_mul(r, G))
    h = _sha512_int(R + A + msg) % L
    return R + int.to_bytes((r + h * a) % L, 32, "little")


def verify(public, msg, signature):
    if len(public) != 32 or len(signature) != 64:
        return False
    A = _decompress(public)
    R = _decompress(signature[:32])
    if A is None or R is None:
        return False
    s = int.from_bytes(signature[32:], "little")
    if s >= L:
        return False
    h = _sha512_int(signature[:32] + public + msg) % L
    return _equal(_mul(s, G), _add(R, _mul(h, A)))


VERSION = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$")
URL = re.compile(r"^https://github\.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/[A-Za-z0-9._-]+/[A-Za-z0-9._-]+\.wasm$")


def index_problems(index):
    """The shape the app accepts (src/app/voice_index.cpp checks the same)."""
    bad = []
    if index.get("schema") != "forevertas.voice-index/1":
        bad.append("schema must be forevertas.voice-index/1")
    if not isinstance(index.get("serial"), int) or index["serial"] < 1:
        bad.append("serial must be a positive integer")
    modules = index.get("modules")
    if not isinstance(modules, list) or not modules:
        return bad + ["modules must be a non-empty list"]
    seen = set()
    for m in modules:
        v = m.get("version") if isinstance(m, dict) else None
        if not isinstance(v, str) or not VERSION.match(v):
            bad.append(f"bad version {v!r}")
            continue
        if v in seen:
            bad.append(f"{v}: listed twice")
        seen.add(v)
        if not isinstance(m.get("interface"), int):
            bad.append(f"{v}: interface")
        if not isinstance(m.get("sha256"), str) or not re.fullmatch(r"[0-9a-f]{64}", m["sha256"]):
            bad.append(f"{v}: sha256")
        if not isinstance(m.get("size"), int) or not 0 < m["size"] <= 16 << 20:
            bad.append(f"{v}: size must be 1 byte to 16 MiB")
        if not isinstance(m.get("url"), str) or not URL.match(m["url"]):
            bad.append(f"{v}: url must be a .wasm of ForeverTAS-Voice's releases")
        if not isinstance(m.get("min_app"), str) or not VERSION.match(m["min_app"]):
            bad.append(f"{v}: min_app")
        for k in ("requires", "optional"):
            if not isinstance(m.get(k, []), list) or not all(isinstance(x, str) for x in m.get(k, [])):
                bad.append(f"{v}: {k} must be a list of capability names")
        if not isinstance(m.get("changelog", ""), str):
            bad.append(f"{v}: changelog")
    return bad


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd = argv[1]
    if cmd == "keygen":
        if os.path.exists(argv[2]):
            print(f"{argv[2]} exists; not overwritten", file=sys.stderr)
            return 1
        seed = os.urandom(32)
        fd = os.open(argv[2], os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(base64.b64encode(seed).decode() + "\n")
        print(base64.b64encode(public_key(seed)).decode())
        return 0
    if cmd == "public":
        seed = base64.b64decode(open(argv[2]).read().strip())
        print(base64.b64encode(public_key(seed)).decode())
        return 0
    if cmd == "sign" and len(argv) in (4, 5):
        data = open(argv[3], "rb").read()
        bad = index_problems(json.loads(data))
        if len(argv) == 5:
            last = json.load(open(argv[4])).get("serial", 0)
            if json.loads(data).get("serial", 0) <= last:
                bad.append(f"serial {json.loads(data).get('serial')} is not above the last published index's {last}")
        if bad:
            print("not signed:\n  " + "\n  ".join(bad), file=sys.stderr)
            return 1
        seed = base64.b64decode(open(argv[2]).read().strip())
        signature = sign(seed, data)
        assert verify(public_key(seed), data, signature)
        with open(argv[3] + ".sig", "w") as f:
            f.write(base64.b64encode(signature).decode() + "\n")
        print(f"signed {argv[3]} (serial {json.loads(data)['serial']}) with {base64.b64encode(public_key(seed)).decode()}")
        return 0
    if cmd == "verify" and len(argv) == 4:
        data = open(argv[3], "rb").read()
        signature = base64.b64decode(open(argv[3] + ".sig").read().strip())
        ok = verify(base64.b64decode(argv[2]), data, signature)
        print("good signature" if ok else "BAD signature")
        return 0 if ok else 1
    if cmd == "check-index":
        bad = index_problems(json.load(open(argv[2])))
        print("index ok" if not bad else "\n".join(bad))
        return 0 if not bad else 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
