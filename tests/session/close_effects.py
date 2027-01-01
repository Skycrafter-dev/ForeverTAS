#!/usr/bin/env python3
"""What closing the window leaves behind, told from outside the app: a session with a replay, an edited base, a
whiteboard, another panel shown and a search running is closed as a person does, then its files, its processes and
its next start are checked. On Wayland the app ends without hiding its window (src/app/main.cpp), so what its
destructors do elsewhere must still have happened. Same options as session.py; OUT/effects.json has the state."""
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

import session


class CloseEffects(session.Session):
    def check(self, what, okay, detail=""):
        self.results.append({"check": what, "ok": bool(okay), "detail": str(detail)[:300]})
        print(("ok      " if okay else "FAILED  ") + what + (f": {str(detail)[:300]}" if detail != "" else ""), flush=True)

    def look(self, why):
        """(what the race view shows is session.py's to check)"""

    def state(self):
        status = self.desk.app.tool("get_status", {"include_inputs": True})
        return {"tabs": [(tab["name"], Path(tab["scenario_path"] or "/").name) for tab in self.tabs()],
                "base": status.get("base_script", "").strip()}

    def files(self, folder):
        return sorted(str(path.relative_to(folder)) for path in Path(folder).rglob("*") if not path.is_dir()) \
            if Path(folder).exists() else []

    def left_processes(self):
        """Processes started by the app (they have its HOME) and still running."""
        mark, left = f"HOME={self.home}".encode(), []
        for process in Path("/proc").glob("[0-9]*"):
            try:
                if mark in (process / "environ").read_bytes().split(b"\0") and int(process.name) != self.desk.app_process.pid:
                    left.append((process / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace")[:120])
            except OSError:
                pass
        return left

    def data(self):
        """Every record the app keeps, as text, but its logs."""
        return {name: (self.home / name).read_bytes() for name in self.files(self.home)
                if "/logs/" not in name and "/.cache/" not in name and not name.startswith(".cache/")}

    def has(self, records, text):
        return sorted(name for name, content in records.items() if text.encode() in content)

    def run(self):
        self.results = []
        self.temp = self.out / "tmp"
        self.temp.mkdir(exist_ok=True)
        for old in self.temp.iterdir():
            old.unlink() if not old.is_dir() else None
        self.args.env.append(f"TMPDIR={self.temp}")
        self.desk.start()
        self.desk.fresh_profile(self.home, {"paths/packsDirectory": self.args.packs})
        try:
            self.launch()
            for attempt in range(4):   # (the portal can be slow the first time)
                try:
                    self.open_replay(self.replays[0])
                    break
                except session.DeskError:
                    if attempt == 3:
                        raise
                    time.sleep(3)
            self.session_before_close()
            before = self.state()
            log = Path(self.desk.log_path())
            self.close_and_check(before, log)
        except Exception:
            try:
                self.desk.screenshot(self.out / "failed.png")
            except Exception as error:  # noqa: BLE001
                print(f"no screenshot: {error}", flush=True)
            raise
        finally:
            self.desk.stop()
        (self.out / "effects.json").write_text(json.dumps(self.results, indent=1))
        failed = [result["check"] for result in self.results if not result["ok"]]
        print(f"{len(self.results)} checks, {len(failed)} failed", flush=True)
        return 1 if failed else 0

    def session_before_close(self):
        try:
            self.place_a_drawing()
            self.placed = True
        except session.DeskError as error:   # (its tools are out of reach in the window's default layout)
            self.placed = False
            print(f"skipped the whiteboard: {error}", flush=True)
        self.type_in_base("0.77 steer 12345")
        # a search that has found results, still running at the close; the last thing before it: another panel shown
        self.move_start_search()
        time.sleep(8)
        self.panel_tab("Driven runs")

    def place_a_drawing(self):
        self.click_item(self.item("whiteboardModeToggle"))
        self.click_item(self.item("whiteboardToolButton_ellipse", timeout=10))
        time.sleep(1)
        area = self.item("whiteboardBoardArea", reachable=False)
        x, y = area["x"] + area["width"] * 0.4, area["y"] + area["height"] * 0.5
        self.desk.drag(x, y, x + 160, y + 60, ms=1500)
        self.check("a drawing is on the whiteboard", self.drawing_shown())
        # placed in the map, it is kept (the panel is made taller: its button is below the panel's edge)
        size = self.item("whiteboardToolButton_ellipse", reachable=False)
        x, y = size["x"], size["y"] + size["height"]
        for edge in range(20, 40, 3):
            if any(item["reaches"] for item in self.desk.items(name="whiteboardPlaceButton")):
                break
            self.desk.drag(x, y + edge, x, y + edge + 160, ms=1500)
            time.sleep(1)
        self.click_item(self.item("whiteboardPlaceButton", timeout=10))
        time.sleep(1.5)

    def type_in_base(self, line):
        self.click_item(self.panel_item("Base", "baseInputScriptTextArea"))
        self.desk.key("ctrl+End")
        self.desk.key("Return")
        self.desk.type(line)
        self.settle()

    def close_and_check(self, before, log):
        self.check("a search runs at the close", self.search()["running"])
        started = time.monotonic()
        try:
            self.desk.close_app(timeout=30)
            took = round((time.monotonic() - started) * 1000)
            self.check("the app ended by itself, exit 0", self.desk.app_process.returncode == 0,
                       self.desk.app_process.returncode)
            print(f"        closed in {took} ms", flush=True)
        except session.DeskError as error:
            self.check("the app ended by itself, exit 0", False, error)
            self.desk.app_process.wait(20)
        text = log.read_text(errors="replace")
        self.check("the log is whole and says closed normally", "=== ForeverTAS closed normally" in text[-400:], text[-120:].strip())
        self.check("the search was stopped, not cut", "search stopped" in text)
        in_place = self.args.desktop != "x11"
        self.check("the window was " + ("not hidden" if in_place else "hidden"),
                   ("window: visibility 0" in text) != in_place)
        time.sleep(0.5)
        self.check("no process of the app is left", not self.left_processes(), self.left_processes())
        self.check("no temporary file is left", not self.files(self.temp), self.files(self.temp))
        runtime = [name for name in self.files(getattr(self.desk, "runtime", self.temp)) if re.search("forevertas|mcp", name, re.I)]
        self.check("no lock or socket is left", not runtime, runtime)
        logs = [name for name in self.files(self.home) if name.endswith(".lock")]
        self.check("no lock is left in the profile", not logs, logs)
        records = self.data()
        self.check("the line typed in the base is saved", self.has(records, "steer 12345"), self.has(records, "steer 12345"))
        settings = records.get(".config/ForeverTAS/ForeverTAS.conf", b"").decode()
        if self.placed:
            self.check("the drawing placed in the map is saved", "boardsV2" in settings and "canvasWidth" in settings)
        self.check("the panel shown last is in the saved layout", '\\"current\\":\\"attempts\\"' in settings)
        broken = []
        for name, content in records.items():
            if name.endswith(".json"):
                try:
                    json.loads(content)
                except ValueError:
                    broken.append(name)
        self.check("every saved record can be read", not broken, broken)
        self.kept = sorted(re.sub(r"[0-9a-f]{8,}[0-9a-f-]*|\d{3,}[\d_T.:-]*", "#", name) for name in records)
        (self.out / "kept.txt").write_text("\n".join(self.kept) + "\n")
        self.check("settings, tabs, the TAS and the search's results are on disk", len(self.kept) >= 4, len(self.kept))

        self.launch()
        self.wait_for(lambda: not self.desk.app.tool("race_view")["loading"], 60)
        after = self.state()
        self.check("the same tabs", after["tabs"] == before["tabs"], after["tabs"])
        self.check("the same base, with the line typed",
                   after["base"].startswith(before["base"].split("\n")[0]) and "steer 12345" in after["base"],
                   after["base"][-60:])
        shown = [item["text"] for item in self.desk.items() if item["text"]]
        self.check("no word of a crash or a bad close", not [t for t in shown if re.search("crash|did not close", t, re.I)],
                   [t for t in shown if re.search("crash|did not close", t, re.I)])
        results = [name for name in records if re.search(r"/restart-[^/]*\.json$", name)]
        self.check("the stopped search's results are on disk", results, len(results))
        new = Path(self.desk.log_path()).read_text(errors="replace")
        self.check("the next session's log says nothing of a bad close",
                   not re.search("previous session|crashed|did not close|not finished", new, re.I),
                   re.findall(".*(?:previous session|crashed|did not close|not finished).*", new, re.I)[:2])
        # with no search, a line still being typed
        self.type_in_base("0.88 steer 23456")
        self.desk.close_app(timeout=30)
        self.check("closed again, with no search", self.desk.app_process.returncode == 0)
        self.check("the line still being typed is saved", self.has(self.data(), "steer 23456"))

    def panel_tab(self, name):
        tabs = self.tabs_named(name)
        if tabs:
            self.click_item(tabs[0])

    def drawing_shown(self):
        return self.wait_for(lambda: self.desk.items(name="whiteboardDrawingItem"), 10) is not None


session.Session = CloseEffects
if __name__ == "__main__":
    session.main()
