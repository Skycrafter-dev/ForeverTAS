#!/usr/bin/env python3
"""Read-only coverage inventory; no reflection or generic runtime invocation."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "docs" / "LOCAL_CONTROL_COVERAGE.md"
MCP = {
    "get_status": "Subset: app.status, search.status and viewer.clock",
    "list_components": "Not yet: catalog lookup, not raw object invocation",
    "get_documentation": "Subset: app.explain resolves control topics and manual sections",
    "load_scenario": "Subset: open the built-in A12 Guided First Run only; no filenames or arbitrary imports",
    "get_map_layout": "Subset: viewer.seek resolves selected-run pickup/finish; no map layout query",
    "get_input_script": "Subset: tas.inputs previews the current base",
    "set_input_script": "Subset: tas.add_input only appends a validated command after review",
    "use_best_as_base": "Not yet: revision-bound preview and diff needed",
    "simulate": "Not yet: explicit compute budget needed",
    "configure_search": "Subset: horizon, modifier flags, selected strategy read and the dedicated speed-search composition",
    "evaluate_base": "Not yet: reuse the controller's evaluation lifecycle",
    "start_search": "Subset: ordinary local search.start is reviewed; validated optimized-CPU speed composition can start directly",
    "wait_for_search": "Subset: search.status and a one-shot local progress ping for the composed velocity search",
    "stop_search": "Subset: search.stop, current local search only, reviewed",
    "get_best_result": "Subset: read only the current tab’s current/retained result; never promote or search History",
    "get_search_history": "Subset: open one explicitly selected saved local History row in a new tab; no automated listing or row selection",
    "save_input_script": "Excluded: no arbitrary file destinations",
    "list_tabs": "Subset: tabs.list, count and up to 16 tab names",
    "capture_window": "Excluded: no screenshots or arbitrary paths",
}


def source(path):
    return (ROOT / path).read_text(encoding="utf-8")


def anchor_ids():
    # Match the explicit adapter map, not all dotted strings in Main.qml.
    ui = source("qml/Main.qml")
    voice = ui.partition("    function beginVoicePath(")[2].partition("    LocalActionTrail {")[0]
    adapters = voice.partition("const paths = {")[2].partition("const route = paths[key]")[0]
    pass_route = voice.partition("const byPass = ")[2].partition("\n")[0]
    pass_route += voice.partition("const byWindow = ")[2].partition("\n")[0]
    key = r"([a-z]+\.[a-z_]+)"
    return set(re.findall(r'"' + key + r'"\s*:', adapters)) | set(
        re.findall(r'key === "(passes\.[a-z_]+)"', pass_route)) | set(
        re.findall(r'key === "(search\.set_build_on_best)"', voice))


def rows():
    registry = "src/app/local_intent.cpp"
    anchors = anchor_ids()
    for m in re.finditer(r'\{A::(\w+), E::(\w+), "([^"]+)",\s*"([^"]+)",', source(registry)):
        action, effect, name, example = m.groups()
        yield dict(kind="command", file=registry, id=name, policy=effect,
                   enum=action, example=example,
                   cue="guided" if name in anchors else "inline review" if name == "search.stop" else "answer")
    protocol = "src/app/mcp_protocol.cpp"
    for name in re.findall(r'^ "name": "([^"]+)"', source(protocol), re.M):
        yield dict(kind="mcp", file=protocol, id=name, scope=MCP.get(name, "Unreviewed"))
    for directory in ("src/app", "src/viewer"):
        for path in sorted((ROOT / directory).rglob("*.h")):
            rel = str(path.relative_to(ROOT))
            if path.stem.startswith("local_"):
                continue
            body = re.sub(r"//[^\n]*", "", source(rel))
            for pattern, kind in [
                (r"\bQ_INVOKABLE\s+[^;{}()]+?\b(\w+)\s*\(", "invokable"),
                (r"\bQ_PROPERTY\s*\([^)]*?\bWRITE\s+(\w+)", "writable"),
            ]:
                for m in re.finditer(pattern, body):
                    yield dict(kind=kind, file=rel, id=m[1], line=body.count("\n", 0, m.start()) + 1)
    # This is a source inventory, not the number of enabled controls at runtime.
    # A Repeater may create many instances and one action can have several views.
    pattern = re.compile(r"^\s*(?:\w+\s*:\s*)?((?:Themed)?(?:Button|MenuItem|CheckBox|Switch)|"
                         r"Shortcut|ToolButton|Action|ComboBox|ThemedComboBox)\s*\{", re.M)
    for path in sorted((ROOT / "qml").rglob("*.qml")):
        if path.name in {"LocalCommandPalette.qml", "LocalVoiceControl.qml"}:
            continue
        rel = str(path.relative_to(ROOT))
        body = source(rel)
        for m in pattern.finditer(body):
            yield dict(kind="qml", file=rel, id=m[1], line=body.count("\n", 0, m.end()) + 1)


def report(records):
    commands = [item for item in records if item["kind"] == "command"]
    mcp = [item for item in records if item["kind"] == "mcp"]
    controls = json.loads(source("help/controls.json"))
    entries = sum(bool(item.get("title")) for item in controls.values())
    totals = Counter(row["kind"] for row in records)
    qml = Counter(row["id"] for row in records if row["kind"] == "qml")
    native = Counter(row["file"] for row in records if row["kind"] in {"invokable", "writable"})
    lines = [
        "# Local control: surface inventory", "",
        "Generated by `python3 tools/local_control_inventory.py`. Use `--json` for every source location, "
        "`--check` for drift. See [policy and roadmap](LOCAL_CONTROL.md).", "",
        "## Executable command families", "",
        f"{len(commands)} allowlisted command families. Parameters, aliases and combinations are not counted "
        "as separate features. Examples require the appropriate active tab, run or search.", "",
        f"app.explain also searches {entries} named help entries in {len(controls)} control mappings "
        "(including aliases), then the bundled manual. Answering a feature question does not grant execution.", "",
        f"{len(anchor_ids())} action IDs have an explicit cursor-guided route. The cursor presents at its native target "
        "before navigation or mutation. Missing controls block guided writes; typed/reduced-motion is separate. "
        "Some guided routes only present an explicit review. Stop keeps its inline review without waiting.", "",
        "Additional bounded workflows: [contextual pickup/finish navigation](LOCAL_REPLAY_EVENTS.md), "
        "[the Brake-writer exclusion](LOCAL_PASS_SUBSET_ACTION.md), [replay-bound pass windows](LOCAL_PASS_WINDOWS.md), "
        "[selected strategy inspection](LOCAL_STRATEGY_INSPECTION.md), [Basic Build on best](LOCAL_BUILD_ON_BEST.md), "
        "[native current-result inspection](LOCAL_CURRENT_RESULT.md), "
        "[selected History vs. the loaded Comparison car](LOCAL_CHECKPOINT_COMPARISON.md), "
        "[selected saved History copies and the dependent checkpoint jump](LOCAL_HISTORY_COPY.md), "
        "[the installed Guided First Run](LOCAL_GUIDE_OPEN.md), "

        "and the streamed, locally committed checkpoint speed-search plan described in [the architecture](LOCAL_CONTROL.md).", "",
        "| Stable ID | Policy | Cue | Example |", "|---|---|---|---|",
    ]
    lines.extend("| `{id}` | {policy} | {cue} | `{example}` |".format(**row) for row in commands)
    lines += ["", "## Existing MCP surface", "",
              f"{len(mcp)} upstream tools. This is a comparison, not a link to the command processor. "
              "The native palette does not forward prompts or enable MCP.", "",
              "| Tool | Native coverage or gap |", "|---|---|"]
    lines.extend("| `{id}` | {scope} |".format(**row) for row in mcp)
    lines += ["", "## Desktop surface to review", "",
              f"Static scan: {totals['invokable']} Q_INVOKABLE declarations and {totals['writable']} property "
              f"setters in app/viewer headers, plus {totals['qml']} selected QML control declarations. "
              "This includes internal helpers and duplicate views. It omits generated instances, other widget "
              "types, some multiline declarations, value-dependent actions and implicit interactions. "
              "These are discovery counts, **not** a denominator for a product coverage percentage. "
              "A method name or an enabled control is never authority to call it.", "",
              "QML declarations: " + ", ".join(f"{key} {count}" for key, count in sorted(qml.items())) + ".", "",
              "| Native header | Invokables and writable properties |", "|---|---:|"]
    lines.extend(f"| [`{name}`](../{name}) | {count} |" for name, count in native.most_common())
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--json", action="store_true")
    args = parser.parse_args()
    inventory = list(rows())
    if args.json:
        print(json.dumps(inventory, ensure_ascii=False, indent=2))
        return 0
    content = report(inventory)
    if args.check:
        command_ids = {row["id"] for row in inventory if row["kind"] == "command"}
        if anchor_ids() != command_ids - {"app.status", "app.help", "app.explain", "search.status",
                                        "search.stop", "search.strategy_settings", "search.current_best", "tas.inputs", "tabs.list",
                                        "viewer.clock", "passes.list", "history.compare_first_pickup",
                                        "viewer.telemetry", "map.checkpoints", "app.available", "search.base_score",
                                        "history.list", "analysis.attempt_preview", "setups.list", "search.condition", "tas.list", "tas.inputs_between",
                                        "app.undo_voice_edit", "app.redo_voice_edit", "settings.time_unit", "settings.toggle",
                                        "map.inspect_layout", "analysis.compare_lines", "map.nearest_checkpoint", "app.examples_about", "search.setup_summary",
                                        "passes.describe", "map.whiteboard", "map.drawings_visible",
                                        "viewer.trajectory", "passes.list_all", "search.list_options", "viewer.input_jump", "results.folder", "search.restart_on_goal", "viewer.rewind"}:
            print("Review caption-only commands and live control routes.", file=sys.stderr)
            return 1
        if {row["id"] for row in inventory if row["kind"] == "mcp"} != set(MCP):
            print("Review MCP surface changes before updating the inventory.", file=sys.stderr)
            return 1
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != content:
            print("Stale local control inventory.", file=sys.stderr)
            return 1
    else:
        OUT.write_text(content, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
