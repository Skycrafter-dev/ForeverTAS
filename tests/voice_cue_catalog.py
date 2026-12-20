"""A newly added catalog command must opt into a semantic guide, not disappear silently.
This is a routing inventory, not evidence that every possible UI state was exercised."""
from pathlib import Path
import re,sys
root=Path(sys.argv[1])
registry=(root/"src/app/local_intent.cpp").read_text(encoding="utf-8")
ui=(root/"qml/Main.qml").read_text(encoding="utf-8")
ids=set(re.findall(r'\{A::\w+,\s*E::\w+,\s*"([\w.]+)"',registry))
semantic=set(re.findall(r'"([\w.]+)"\s*:\s*\[',ui[ui.index("function voiceRoute("):ui.index("function appendPassSelection(")]))
special={"passes.enable","passes.disable","passes.undo","passes.set_window","search.set_build_on_best"}
for item in special:
    assert 'key === "'+item+'"' in ui, f"{item} lost its specialized guide"
assert len(ids)>100, "catalog extraction failed"
missing=ids-semantic-special
assert not missing, f"No live presentation for: {sorted(missing)}"
for item in ("target","box_place","box_size","condition","point_place_v1","target_translate_v1","target_resize_v1","target_radial_v1"):
    assert item in semantic,f"Missing structured route: {item}"
assert 'key==="window"' in ui and 'appendPassSelection(steps,row)' in ui
print(f"{len(ids)} native catalog IDs have a presentation; eight structured routes plus real per-pass windows.")
