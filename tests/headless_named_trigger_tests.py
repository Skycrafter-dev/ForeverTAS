#!/usr/bin/env python3
"""Real CLI request-local trigger tests; no GUI stores, external services or devices."""
import copy
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

def main(binary, packs, replay):
    binary, packs, replay = (str(Path(x).resolve()) for x in (binary, packs, replay))
    box = {"kind": "box", "name": "Whole stadium", "center": [0, 0, 0], "size": [40000]*3}
    shape = {"kind":"shape", "name":"Test floor", "origin":[0,-500,0], "plane":"xz", "depth":1000,
             "vertices":[[-20000,-20000],[20000,-20000],[20000,20000],[-20000,20000]]}
    pose = {"kind":"pose", "name":"Anchor", "position":[2300,-40,1700]}
    triggers = [box, shape, pose]
    settings = {"schema":1,"backend":"optimized-cpu","attempts":2,"horizon_ms":1600,"validation_seed":23,
                "extract_replay_inputs":True,
                "modifiers":[{"id":"input-insertion","settings":{"minTimeMs":"100","maxTimeMs":"450","seed":"23",
                            "steerMode":"absolute","steerEnabled":"true","steerMinCount":"1","steerMaxCount":"1",
                            "steerMinHoldMs":"90","steerMaxHoldMs":"130"}}],
                "target":{"id":"scripted-target","settings":{"minTimeMs":"1500","maxTimeMs":"1500",
                         "script":'min distance(car.position, "Anchor")\nmin distance(car.position, "Test floor")'}},
                "condition":'inside(WholeStadium) && inside("Test floor")\ndistance(car.position, Anchor) >= 0',
                "condition_triggers":triggers}
    with tempfile.TemporaryDirectory(prefix="ft-trigger-cli-") as temp:
        t = Path(temp)
        for key in ("home","data","config","cache","tmp"):
            (t/key).mkdir()
        env = dict(os.environ, HOME=str(t/"home"), XDG_DATA_HOME=str(t/"data"), XDG_CONFIG_HOME=str(t/"config"),
                   XDG_CACHE_HOME=str(t/"cache"), TMPDIR=str(t/"tmp"), QT_QPA_PLATFORM="offscreen")
        counter = 0
        def run(cfg, code, expect=""):
            nonlocal counter
            counter += 1
            out = t/str(counter)
            out.mkdir()
            path = out/"request.json"
            path.write_text(json.dumps(cfg, allow_nan=False))
            child = subprocess.run([binary,"--search",str(path),"--packs",packs,"--replay",replay,
                                    "--out",str(out),"--threads","1"],env=env,capture_output=True,timeout=60)
            diag = (child.stderr + child.stdout).decode("utf-8","replace")
            result = out/"result.json"
            if child.returncode != code or expect not in diag or result.exists() != (code == 0):
                raise AssertionError(f"case {counter}: wanted {code}/{expect!r}, got {child.returncode}: {diag[-1200:]}")
            return json.loads(result.read_text()) if code == 0 else None

        # Same named geometry is used in the filter AND both Custom objectives.
        pos = run(settings, 0)
        assert len(pos["objective_scores"]) == 2 and abs(pos["objective_scores"][0]) > 0 and pos["objective_scores"][1] == 0
        # The comparable legacy custom-only request (a universally true filter
        # above) has exactly the same score, full input sequence and winner.
        legacy = copy.deepcopy(settings)
        del legacy["condition_triggers"], legacy["condition"]
        legacy["target"]["settings"]["triggers"] = (
            "box\tWhole stadium\t0 0 0 40000 40000 40000\n"
            "shape\tTest floor\t0 -500 0 1 1000 -20000 -20000 20000 -20000 20000 20000 -20000 20000\n"
            "pose\tAnchor\t2300 -40 1700\n")
        old = run(legacy, 0)
        for key in ("score", "objective_scores", "time_ms", "winner", "attempts", "inputs"):
            assert pos[key] == old[key], key
        assert pos.get("winning_iteration") == old.get("winning_iteration")
        # Translate just the qualifying box: every row now fails eligibility.
        outside = copy.deepcopy(settings)
        outside["condition_triggers"][0]["center"] = [900000]*3
        run(outside, 3)
        # Real parser's pose/box scopes and unresolved-name check are not weakened.
        wrong = copy.deepcopy(settings)
        wrong["condition"] = "inside(Anchor)"
        run(wrong,2,"pose")
        absent = copy.deepcopy(settings)
        absent["condition"] = 'inside("Missing")'
        run(absent,2,"trigger")
        both = copy.deepcopy(settings)
        both["target"]["settings"]["triggers"] = ""
        run(both,2,"not both")
        def bad(snapshot, text):
            c = copy.deepcopy(settings)
            c["condition_triggers"] = snapshot
            run(c,2,text)
        for snap, msg in [
            ({}, "expected an array"), ([{}], "kind must"), ([dict(box,name=" \t ")], "nonempty"),
            ([dict(box,name="A\nB")],"control character"), ([dict(box,name="x"*257)],"256 UTF-8 bytes"),
            ([box,dict(pose,name="wholestadium")],"ambiguous"), ([dict(box,scope="profile")],"unknown key"),
            ([dict(pose,rotation=[0,0,0,1])],"unknown key"), ([dict(box,center=[True,0,0])],"finite"),
            ([dict(box,center=[1e11,0,0])],"finite"), ([dict(box,size=[1,0,1])],"dimension"),
            ([dict(box,center=[1,2])],"[x,y,z]"), ([dict(shape,plane="za")],"plane"),
            ([dict(shape,depth=-2)],"dimension"), ([dict(shape,vertices=[[0,0],[1,1]])],"3 to 256"),
            ([dict(shape,vertices=[[0,0],[2,2],[0,2],[2,0]])],"simple"),
            ([dict(shape,vertices=[[0,0],[1,1],[2,2]])],"simple"),
            ([dict(shape,vertices=[[0,0],[1,2],[1,2]])],"simple"),
            ([dict(shape,vertices=[[0,0],[2,0],[0]])],"[u,v]"),
            ([dict(shape,vertices=[[0,0]]*257)],"3 to 256"), ([box]*257,"at most 256"),
        ]:
            bad(snap,msg)
        ring = [[math.cos(2*math.pi*j/256)*100, math.sin(2*math.pi*j/256)*100] for j in range(256)]
        bad([dict(shape,name=f"ring {j}",vertices=ring) for j in range(17)],"4096 polygon corners")
        print(f"PASS {counter} native CLI named-trigger cases, A12 score={pos['score']} objectives={pos['objective_scores']}; full legacy result parity")
if __name__ == "__main__":
    main(*sys.argv[1:])
