#!/usr/bin/env python3
"""Build a test-only replacement binary without touching a compatible app build."""
import json
from pathlib import Path
import shlex
import subprocess
import sys

if len(sys.argv) != 3:
    raise SystemExit(f"Usage: {sys.argv[0]} PINNED_APP_BUILD NEW_SCRATCH_OUTPUT")
build = Path(sys.argv[1]).resolve(strict=True)
source = Path(__file__).resolve().parents[1]
out = Path(sys.argv[2]).resolve()
if out.is_relative_to(build) or out.is_relative_to(source) or build.is_relative_to(out):
    raise SystemExit("Use an independent scratch directory")
out.mkdir(mode=0o700, parents=True, exist_ok=True)
db = json.loads((build / "compile_commands.json").read_text())

def entry(suffix):
    match, = (c for c in db if c["file"].endswith("/" + suffix))
    return match

control = entry("src/app/local_control.cpp")
parent = Path(control["file"]).parents[2]
sha = subprocess.check_output(["git", "-C", str(parent), "rev-parse", "HEAD"], text=True).strip()
if sha != "efb4c6295b4a59b2138272552c990d1e46bd31fd":
    raise SystemExit("This fixture expects the pinned progressive app checkout and build")
if subprocess.check_output(["git", "-C", str(parent), "status", "--porcelain"], text=True):
    raise SystemExit("Use the clean pinned read-only checkout")

def compile_for(suffix, sample):
    args = shlex.split(sample["command"])
    args[1:1] = ["-I" + str(source / "src")]
    output = args.index("-o") + 1
    object_file = out / (Path(suffix).stem + ".o")
    args[output] = str(object_file)
    args[args.index(sample["file"])] = str(source / suffix)
    args = ["-O1" if flag == "-O3" else flag for flag in args]
    subprocess.run(args, cwd=build, check=True)
    return str(object_file)

extras = [compile_for("src/app/" + name + ".cpp", control) for name in (
    "local_control", "local_intent", "local_pass_subset",
    "local_pass_subset_tab", "local_pass_subset_intent")]
test = entry("tests/local_control_tests.cpp")
test_old_object = shlex.split(test["command"])[shlex.split(test["command"]).index("-o") + 1]
test_new_object = compile_for("tests/local_control_tests.cpp", test)
cmd = subprocess.check_output(["ninja", "-C", str(build), "-t", "commands", "forevertas-local-control-tests"],
                              text=True).strip().splitlines()[-1]
args = shlex.split(cmd)
if args[:2] != [":", "&&"] or args[-2:] != ["&&", ":"]:
    raise SystemExit("Unexpected pinned link plan")
args = [a for a in args[2:-2] if not a.startswith("-Wl,--dependency-file")]
i = args.index(test_old_object)
args[i:i+1] = [test_new_object, *extras]
args[args.index("-o")+1] = str(out / "forevertas-pass-subset-test")
subprocess.run(args, cwd=build, check=True)
print("Linked pass-only replacements to pinned native app and unchanged QML at", sha)
