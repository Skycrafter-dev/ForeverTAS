#!/usr/bin/env python3
"""Write the voice module index (docs/VOICE_MODULES.md) for a ForeverTAS-Voice release. Standard library only.

  make-index.py OUT.json --serial N --module FILE.wasm --version V --min-app A --changelog TEXT
                [--previous OLD.json] [--tag voice-modules] [--selftest-cases N] [--built-from SHA]
                [--requires NAME ...]

Lists the given module (its sha256 and size taken from the file) and keeps every other version of --previous, newest
first. The serial must be higher than the previous index's: the app refuses an index older than the one it has.
Checks the result with voice-sign.py's index rules; the index is then signed on the signing computer
(voice-sign.py sign KEYFILE OUT.json) and published with its .sig and the module on the tag's release.
"""
import argparse, hashlib, importlib.util, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("voice_sign", os.path.join(HERE, "voice-sign.py"))
voice_sign = importlib.util.module_from_spec(spec)
spec.loader.exec_module(voice_sign)


def version_key(v):
    core, _, pre = v.partition("-")
    nums = tuple(int(x) for x in core.split("."))
    parts = tuple((0, int(p)) if p.isdigit() else (1, p) for p in pre.split(".")) if pre else ()
    return nums, 0 if pre else 1, parts


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("out")
    a.add_argument("--serial", type=int, required=True)
    a.add_argument("--module", required=True)
    a.add_argument("--version", required=True)
    a.add_argument("--min-app", required=True)
    a.add_argument("--changelog", required=True)
    a.add_argument("--previous")
    a.add_argument("--tag", default="voice-modules")
    a.add_argument("--selftest-cases", type=int, default=0)
    a.add_argument("--built-from", default="")
    a.add_argument("--requires", nargs="*", default=[])
    args = a.parse_args()

    data = open(args.module, "rb").read()
    if data[:4] != b"\0asm":
        sys.exit(f"{args.module} is not a WebAssembly module")
    name = f"forevertas-voice-{args.version}.wasm"
    entry = {"version": args.version, "interface": 1, "min_app": args.min_app, "requires": args.requires, "optional": [],
             "sha256": hashlib.sha256(data).hexdigest(), "size": len(data),
             "url": f"https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/{args.tag}/{name}",
             "changelog": args.changelog, "selftest": {"cases": args.selftest_cases}, "built_from": args.built_from}
    modules = [entry]
    if args.previous:
        old = json.load(open(args.previous))
        if args.serial <= old.get("serial", 0):
            sys.exit(f"serial {args.serial} is not above the previous index's {old.get('serial')}")
        modules += [m for m in old.get("modules", []) if m.get("version") != args.version]
    modules.sort(key=lambda m: version_key(m["version"]), reverse=True)
    index = {"schema": "forevertas.voice-index/1", "serial": args.serial, "modules": modules}
    bad = voice_sign.index_problems(index)
    if bad:
        sys.exit("index not written:\n  " + "\n  ".join(bad))
    with open(args.out, "w") as f:
        json.dump(index, f, indent=1)
        f.write("\n")
    print(f"{args.out}: serial {args.serial}, {len(modules)} module(s); sign it, then publish it with "
          f"{os.path.basename(args.out)}.sig and {name} on the {args.tag} release")


if __name__ == "__main__":
    main()
