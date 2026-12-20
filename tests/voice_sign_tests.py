#!/usr/bin/env python3
"""packaging/voice/voice-sign.py: RFC 8032 vectors, keygen/sign/verify, index checks, and the app accepting what it signs.
Usage: voice_sign_tests.py VOICE_INDEX_TESTS_BINARY"""
import base64, importlib.util, json, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "packaging", "voice", "voice-sign.py")
spec = importlib.util.spec_from_file_location("voice_sign", TOOL)
vs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vs)
failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print("FAIL:", what)


# RFC 8032 section 7.1, tests 1 and 2.
sk = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
check(vs.public_key(sk).hex() == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "RFC 8032 test 1 key")
check(vs.sign(sk, b"").hex() == "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", "RFC 8032 test 1 signature")
sk2 = bytes.fromhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")
sig2 = vs.sign(sk2, b"\x72")
check(sig2.hex() == "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00", "RFC 8032 test 2 signature")
check(vs.verify(vs.public_key(sk2), b"\x72", sig2) and not vs.verify(vs.public_key(sk2), b"\x73", sig2), "verify")

with tempfile.TemporaryDirectory() as d:
    key, index = os.path.join(d, "test.key"), os.path.join(d, "voice-index.json")
    run = lambda *a: subprocess.run([sys.executable, TOOL, *a], capture_output=True, text=True)
    r = run("keygen", key)
    pub = r.stdout.strip()
    check(r.returncode == 0 and len(base64.b64decode(pub)) == 32, "keygen")
    if os.name == "posix":  # (Windows has no POSIX permission bits; the key stays in the user's folder)
        check(oct(os.stat(key).st_mode & 0o777) == "0o600", "the key file is private")
    check(run("keygen", key).returncode != 0, "keygen never overwrites a key")
    entry = {"version": "0.5.0-preview.1", "interface": 1, "min_app": "0.5.0", "sha256": "c" * 64, "size": 123456,
             "url": "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/forevertas-voice-0.5.0-preview.1.wasm",
             "requires": ["app.status"], "changelog": "First preview.", "selftest": {"cases": 200}}
    with open(index, "w") as f:
        json.dump({"schema": "forevertas.voice-index/1", "serial": 1, "modules": [entry]}, f, indent=1)
    check(run("check-index", index).returncode == 0, "check-index")
    check(run("sign", key, index).returncode == 0, "sign")
    check(run("sign", key, index, index).returncode == 1, "sign refuses a serial that is not above the last index's")
    check(run("verify", pub, index).returncode == 0, "verify")
    if len(sys.argv) > 1:
        r = subprocess.run([sys.argv[1], "--check", index, pub], capture_output=True, text=True)
        check(r.returncode == 0, "the app accepts the signed index: " + r.stdout + r.stderr)
        other = base64.b64encode(vs.public_key(bytes(32))).decode()
        check(subprocess.run([sys.argv[1], "--check", index, other], capture_output=True).returncode == 1, "the app refuses another key")
    with open(index, "a") as f:
        f.write(" ")
    check(run("verify", pub, index).returncode == 1, "a changed index fails verify")
    bad = dict(entry, url="https://example.com/m.wasm")
    with open(index, "w") as f:
        json.dump({"schema": "forevertas.voice-index/1", "serial": 1, "modules": [bad]}, f)
    check(run("sign", key, index).returncode == 1, "sign refuses a malformed index")

print("voice-sign", "FAILED" if failures else "passed")
sys.exit(1 if failures else 0)
