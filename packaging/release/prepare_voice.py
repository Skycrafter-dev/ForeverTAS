#!/usr/bin/env python3
"""Stage the pinned speech engine (mse) and its C header from its release package, never weights."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def prepare(system, package, output):
    """package: the engine's release folder (SHA256SUMS, include/, linux/, windows/)."""
    spec = json.loads(Path(__file__).with_name("voice.json").read_text())
    if output.exists() or output.is_symlink():
        raise FileExistsError(f"Choose a fresh SDK directory: {output}")
    sums = {}
    for line in (package / "SHA256SUMS").read_text().splitlines():
        digest, name = line.split(maxsplit=1)
        sums[name.lstrip("*")] = digest
    wanted = {spec["headerName"]: ("include/" + spec["headerName"], spec["header"])}
    for name, digest in spec[system].items():
        wanted[name] = (f"{system}/{name}", digest)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        dest = Path(temp) / "sdk"
        dest.mkdir()
        for name, (member, digest) in wanted.items():
            source = package / member
            if source.is_symlink() or not source.is_file():
                raise ValueError(f"Missing regular input: {source}")
            if sums.get(member) != digest or sha256(source) != digest:
                raise ValueError(f"{member}: wrong SHA256; see packaging/release/voice.json")
            shutil.copyfile(source, dest / name)
        dest.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", choices=("linux", "windows"))
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    prepare(args.system, args.package, args.out)
    print(f"Prepared the {args.system} speech engine SDK (no model): {args.out}")
