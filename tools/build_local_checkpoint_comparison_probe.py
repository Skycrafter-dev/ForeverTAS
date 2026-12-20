#!/usr/bin/env python3
"""Compile three changed native objects and a test, reusing pinned GUI archives."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess as sp
import sys

if len(sys.argv) not in (4,5):
    raise SystemExit(f"Usage: {sys.argv[0]} COMPILE_DB_BUILD HISTORY_COPY_BUILD SCRATCH [--native-only|--link-only]")
base, history, out = (Path(arg).resolve() for arg in sys.argv[1:4])
source = Path(__file__).resolve().parents[1]
phase = sys.argv[4] if len(sys.argv)==5 else ""
if phase not in ("","--native-only","--link-only"):
    raise SystemExit("Unknown phase")
if any(out.is_relative_to(dir) or dir.is_relative_to(out) for dir in (source,base,history)):
    raise SystemExit("Use only an independent scratch output directory")
out.mkdir(mode=0o700,parents=True,exist_ok=True)
proof=json.loads((history/"build-proof.json").read_text())
pinned="89aea5e9c26807cc5ecfd56a8777e6a0a6d95c9d"
actual=sp.check_output(["git","-C",str(history.parent/"src"),"rev-parse","HEAD"],text=True).strip()
if actual!=pinned or any(proof.get(key) is None for key in ("test_sha","bin_sha")):
    raise SystemExit("Mismatched History baseline")
for name,key in (("forevertas-local-control-tests","test_sha"),("bin/ForeverTAS","bin_sha")):
    with (history/name).open("rb") as file:
        if hashlib.file_digest(file,"sha256").hexdigest()!=proof[key]:
            raise SystemExit("Mismatched History build evidence")
db=json.loads((base/"compile_commands.json").read_text())

def compile_file(name, donor):
    item,=(entry for entry in db if entry["file"].endswith("/"+donor))
    args=shlex.split(item["command"])
    output_index=args.index("-o")+1
    old=args[output_index]
    new=out/(Path(name).stem+".o")
    args[output_index]=str(new)
    args[args.index(item["file"])]=str(source/name)
    args[1:1]=["-I"+str(source/"src")]
    args=["-O1" if flag=="-O3" else flag for flag in args]
    print("Compile",name,flush=True)
    sp.run(args,cwd=base,check=True)
    return old,str(new)

viewer="src/viewer/race_viewer_controller.cpp"
tab="src/app/tab_session.cpp"
probe="src/app/local_checkpoint_comparison.cpp"
native=(viewer,tab,probe)
if phase!="--link-only":
    for name in native:
        compile_file(name,tab if name==probe else name)
if phase=="--native-only":
    raise SystemExit(0)

test_old,test_new=compile_file("tests/local_checkpoint_comparison_tests.cpp","tests/comparison_car_tests.cpp")
cmd=sp.check_output(["ninja","-C",str(base),"-t","commands","forevertas-comparison-car-tests"],text=True).splitlines()[-1]
args=shlex.split(cmd)
if args[:2]!=[":","&&"] or args[-2:]!=["&&",":"]:
    raise SystemExit("Unexpected pinned link plan")
args=[x for x in args[2:-2] if not x.startswith("-Wl,--dependency-file") and
      x!="CMakeFiles/forevertas-comparison-car-tests.dir/forevertas-comparison-car-tests_autogen/mocs_compilation.cpp.o"]
i=args.index(test_old)
args[i:i+1]=[test_new]+[str(out/(Path(name).stem+".o")) for name in native]
args=[str(history/arg) if arg=="libforevertas_gui.a" else arg for arg in args]
args[args.index("-o")+1]=str(out/"forevertas-replay-comparison-test")
sp.run(args,cwd=base,check=True)
print("Linked only native replacements, using original History GUI archive",pinned)
