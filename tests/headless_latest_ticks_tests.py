#!/usr/bin/env python3
"""A search from the command line with the latest ticks in its Conditions and Custom target:
the CPU engines give the same result, and wrong readings are refused before it starts."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(binary, packs, replay):
    settings = {"schema": 1, "backend": "optimized-cpu", "attempts": 40, "horizon_ms": 1600, "validation_seed": 23,
                "extract_replay_inputs": True,
                "modifiers": [{"id": "input-insertion",
                               "settings": {"minTimeMs": "100", "maxTimeMs": "1300", "seed": "23", "steerMode": "absolute",
                                            "steerEnabled": "true", "steerMinCount": "1", "steerMaxCount": "2"}}],
                "target": {"id": "scripted-target",
                           "settings": {"minTimeMs": "700", "maxTimeMs": "1500",
                                        "script": "let turned = sum_ticks(8, abs(car.velocity.localyaw)) * 0.01\n"
                                                  "max turned + max_ticks(24, car.speed) - ticks_ago(23, car.speed)"}},
                "condition": "ticks_at_least(7, 8, car.speed > 1)\nticks_ago(4, ticks_at_least(2, 3, car.speed > 1))"}
    with tempfile.TemporaryDirectory(prefix="ft-latest-ticks-") as temp:
        root = Path(temp)
        env = dict(os.environ, HOME=str(root), XDG_DATA_HOME=str(root / "data"), XDG_CONFIG_HOME=str(root / "config"),
                   XDG_CACHE_HOME=str(root / "cache"), QT_QPA_PLATFORM="offscreen")

        def run(name, config, code, expect=""):
            out = root / name
            out.mkdir()
            request = out / "request.json"
            request.write_text(json.dumps(config))
            child = subprocess.run([binary, "--search", str(request), "--packs", packs, "--replay", replay, "--out", str(out),
                                    "--threads", "1"], env=env, capture_output=True, timeout=60)
            said = (child.stderr + child.stdout).decode("utf-8", "replace")
            if child.returncode != code or expect not in said:
                raise AssertionError(f"{name}: wanted {code} {expect!r}, got {child.returncode}: {said[-1200:]}")
            return json.loads((out / "result.json").read_text()) if code == 0 else None

        best = run("optimized", settings, 0)
        assert best["winner"] == "mutation" and best["time_ms"] >= 930, best
        reference = run("reference", dict(settings, backend="reference"), 0)
        for key in ("score", "time_ms", "winner", "attempts", "inputs", "winning_iteration"):
            assert best.get(key) == reference.get(key), key
        many = copy.deepcopy(settings)
        many["condition"] = "\n".join(f"ticks_ago({n}, car.speed) >= 0" for n in range(6))
        run("nine", many, 2, "eight")
        inside = dict(settings, condition="ticks_ago(1, " * 6 + "car.speed" + ")" * 6 + " >= 0")
        run("nine-inside", inside, 2, "eight")
        far = dict(settings, condition="ticks_ago(32, car.speed) > 1")
        run("far", far, 2, "ticks_ago")
    print("PASS: latest ticks from the command line")


if __name__ == "__main__":
    main(*(str(Path(argument).resolve()) for argument in sys.argv[1:4]))
