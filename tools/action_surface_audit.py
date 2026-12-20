#!/usr/bin/env python3
"""action_surface_audit.py CAPABILITIES.json SOURCE_DIR: every QObject class in src/app and src/viewer that declares a
Q_INVOKABLE or a writable Q_PROPERTY is either a surface object or excluded by name with a reason (never left out
silently). Prints the counts; exit 1 on a class that is neither."""
import json, os, re, sys

doc = json.load(open(sys.argv[1]))
root = sys.argv[2]
objects = {o["class"] for o in doc["objects"]}
excluded = {e["what"] for e in doc["excluded"] if "::" not in e["what"]}
missing = []
classes = 0
for sub in ("src/app", "src/viewer"):
    for dirpath, _, files in os.walk(os.path.join(root, sub)):
        for name in files:
            if not name.endswith(".h"):
                continue
            text = open(os.path.join(dirpath, name), encoding="utf-8").read()
            # Each class body up to the next class declaration.
            parts = re.split(r"\n(?=\s*class\s+\w+(?:\s+final)?\s*:\s*public\s+\w)", text)
            for part in parts:
                m = re.match(r"\s*class\s+(\w+)(?:\s+final)?\s*:\s*public\s+(\w+)", part)
                if not m or "Q_OBJECT" not in part:
                    continue
                if "Q_INVOKABLE" not in part and not re.search(r"Q_PROPERTY\([^)]*\bWRITE\b", part):
                    continue
                classes += 1
                if m.group(1) not in objects and m.group(1) not in excluded:
                    missing.append(f"{os.path.relpath(os.path.join(dirpath, name), root)}: {m.group(1)}")
caps = doc["capabilities"]
kinds = {}
for c in caps:
    kinds[c["kind"]] = kinds.get(c["kind"], 0) + 1
unreviewed = [c["name"] for c in caps if c["kind"] == "member" and not c.get("reviewed", True)]
print(f"{len(caps)} capabilities {kinds}; {classes} classes with operations: {len(objects)} surface objects, "
      f"{len(excluded)} excluded classes; {len(doc['excluded'])} exclusions; {len(unreviewed)} members not yet classified "
      f"(they ask for confirmation){': ' + ', '.join(unreviewed) if unreviewed else ''}")
for m in missing:
    print("NEITHER A SURFACE OBJECT NOR EXCLUDED:", m)
sys.exit(1 if missing else 0)
