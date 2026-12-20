#!/usr/bin/env python3
"""A TAS session played like a person, for a few minutes: random moves a user makes (open a replay, start and stop
searches, keep the best, switch tabs and panels, scrub, play, change the camera, undo, close and reopen the app...),
each followed by checks of what should have happened, how fast, and what the screen shows. Everything the log says
during a move (freezes, warnings, failures) is counted against that move. The same --seed plays the same moves.

    session.py --app ForeverTAS --packs PACKS --replays A.Replay.Gbx,B.Replay.Gbx --out DIR [--minutes 5] [--seed N]

Writes DIR/report.txt (the findings, with the moves before each), DIR/steps.jsonl and screenshots of each finding.
Exit status 1 when anything was found.
"""

import argparse
import json
import random
import signal
import sys
import threading
import time
import traceback
from datetime import datetime
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import os  # noqa: E402

from desk import DeskError, KWinDesk, SwayDesk, XDesk  # noqa: E402
from log_check import CheckLines, Symbols  # noqa: E402

STOP_BUDGET_MS = 1000
START_BUDGET_MS = 3000
RESPONSE_BUDGET_MS = 250


class Finding(Exception):
    pass


def DayMs():
    now = datetime.now()
    return ((now.hour * 60 + now.minute) * 60 + now.second) * 1000 + now.microsecond // 1000


class PauseWatch(threading.Thread):
    """The machine itself stopped (a virtual machine its host held back): a 50 ms sleep that took over a second.
    The app's freezes then are not the app's doing, nor the moves' slowness."""

    def __init__(self):
        super().__init__(daemon=True)
        self.pauses = []   # (monotonic start, monotonic end, start and end in ms of the day)
        self.lock = threading.Lock()

    def run(self):
        last = time.monotonic()
        while True:
            time.sleep(0.05)
            now = time.monotonic()
            if now - last > 1.0:
                end = DayMs()
                with self.lock:
                    self.pauses.append((last, now, end - round((now - last) * 1000), end))
            last = now

    def since(self, started):
        with self.lock:
            return any(pause[1] > started for pause in self.pauses)

    def overlaps(self, start, end):
        with self.lock:
            return any(pause[2] - 500 <= end and start <= pause[3] + 500 for pause in self.pauses)

    def total(self):
        with self.lock:
            return len(self.pauses), sum(pause[1] - pause[0] for pause in self.pauses)


TIMED_KINDS = {"slow stop", "slow close", "slow", "slow window", "no response"}


class Session:
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        self.out = Path(args.out)
        self.out.mkdir(parents=True, exist_ok=True)
        self.replays = [Path(path) for path in args.replays.split(",")]
        if os.name == "nt":
            from desk_windows import WinDesk
            self.desk = WinDesk(self.out)
        elif args.desktop == "kde":
            self.desk = KWinDesk(self.out, width=args.width, height=args.height, scale=args.scale,
                                 helpers=args.helpers, drm=args.drm)
        elif args.desktop == "x11":
            self.desk = XDesk(self.out, width=args.width, height=args.height, server=args.x_server)
        else:
            self.desk = SwayDesk(self.out, width=args.width, height=args.height, scale=args.scale,
                                 helpers=args.helpers)
        self.home = self.out / "home"
        self.steps = []
        self.findings = {}
        self.log_offset = 0
        self.log_file = None
        self.step_index = 0
        self.last_restart = time.monotonic()
        self.undone_since_look = False
        self.pauses = PauseWatch()
        self.pauses.start()
        self.move_started = time.monotonic()
        # freezes in the app's own code are named when its binaries have symbols (development builds)
        self.symbols = Symbols([Path(args.app.split()[0]).resolve().parent]) if os.name != "nt" else None

    # ---- what happened
    def find(self, kind, what, detail="", shot=True):
        if kind in TIMED_KINDS and self.pauses.since(self.move_started):
            return  # (the machine stopped during this move: its times say nothing of the app)
        key = (kind, what)
        if key in self.findings:
            self.findings[key]["count"] += 1
            return
        entry = {"kind": kind, "what": what, "detail": detail, "count": 1, "step": self.step_index,
                 "moves": [step["move"] for step in self.steps[-8:]]}
        if shot:
            try:
                name = f"finding-{len(self.findings) + 1:02d}.png"
                self.desk.screenshot(self.out / name)
                entry["shot"] = name
            except Exception:  # noqa: BLE001 (the desktop may be what failed)
                pass
        self.findings[key] = entry
        print(f"  FOUND [{kind}] {what} {detail}", flush=True)

    def read_log(self):
        """The log lines written since the last look, checked."""
        path = self.desk.log_path()
        if path is None:
            return
        if self.log_file != path:
            self.log_file, self.log_offset = path, 0
        with open(path, encoding="utf-8", errors="replace") as file:
            file.seek(self.log_offset)
            text = file.read()
        end = text.rfind("\n") + 1
        self.log_offset += len(text[:end].encode("utf-8"))
        _, problems = CheckLines(text[:end].splitlines(), STOP_BUDGET_MS, still_running=True, symbols=self.symbols)
        for problem in problems:
            what = problem["what"]
            if "McpBridge::" in what:
                continue  # the test's own questions to the app (ui_items...), not the app's doing
            if problem.get("spans"):
                # (freezes while the machine itself stopped are not the app's)
                kept = [span for span in problem["spans"] if not self.pauses.overlaps(span[0], span[1])]
                if not kept:
                    continue
                problem["values"] = [span[2] for span in kept]
            detail = f'{max(problem["values"])} ms' if problem["values"] else problem.get("example") or ""
            self.find(problem["kind"], what, detail, shot=problem["kind"] != "Qt warning")

    # ---- the app
    def status(self):
        return self.desk.app.tool("get_status")

    def search(self):
        return self.status()["search"]

    def tabs(self):
        return self.desk.app.tool("list_tabs")["tabs"]

    def responds(self):
        started = time.monotonic()
        self.desk.app.request("ping", {}, timeout=30)
        ms = (time.monotonic() - started) * 1000
        if ms > RESPONSE_BUDGET_MS:
            self.find("slow window", f"the window answered after more than {RESPONSE_BUDGET_MS} ms", f"{ms:.0f} ms")
        return ms

    def settle(self):
        """Once the window has handled the input sent before (an answer from its thread), plus a frame."""
        self.desk.app.request("ping", {}, timeout=30)
        time.sleep(0.05)

    def wait_for(self, predicate, timeout, poll=0.05):
        started = time.monotonic()
        while True:
            value = predicate()
            if value:
                return (time.monotonic() - started) * 1000
            if time.monotonic() - started > timeout:
                return None
            time.sleep(poll)

    def launch(self):
        extra = dict(pair.split("=", 1) for pair in self.args.env)
        self.desk.launch(self.args.app.split(), self.home, extra)
        self.log_file = None
        # a first start offers the guided run
        try:
            item = self.desk.find("Not now", exact=True, timeout=3)
            self.desk.click(item["x"] + item["width"] / 2, item["y"] + item["height"] / 2)
        except DeskError:
            pass

    def item(self, name=None, text=None, timeout=3, **query):
        if name:
            query["name"] = name
        return self.desk.find(text, timeout=timeout, exact=text is not None, **query)

    def click_item(self, item, button="left"):
        self.desk.click(item["x"] + item["width"] / 2, item["y"] + item["height"] / 2, button)

    def enabled(self, name):
        found = [item for item in self.desk.items(name=name) if item["reaches"]]
        return bool(found) and found[0]["enabled"]

    def tabs_named(self, text=None):
        """Tabs a person can click (a panel's in the dock, or a tab bar's), by their name."""
        query = {"text": text, "exact": True} if text else {}
        return [item for item in self.desk.items(**query) if item["reaches"]
                and (item.get("name") == "dockTab" or item["type"] == "TabButton")]

    def blocked(self):
        """Whether something covers the window (a dialog, a menu): the menu bar's File cannot be clicked."""
        return not any(item["reaches"] for item in self.desk.items(text="File", exact=True))

    def close_left_dialogs(self, move):
        """A dialog or menu still open after a move is one the move did not expect: noted, then closed with Escape,
        as a person would."""
        for attempt in range(3):
            if not self.blocked():
                return
            if attempt == 0:
                texts = [item["text"] for item in self.desk.items() if item["text"] and item["reaches"]]
                self.find("dialog", f"a dialog or menu stayed open after {move}", " | ".join(texts[:6]))
            self.desk.key("Escape")
            time.sleep(0.3)
        self.find("dialog", "a dialog does not close with Escape", move)

    # ---- looking at the race
    def look(self, why):
        """What a person sees in the race view: not blank, the car in sight, and drawn where it is."""
        view = self.desk.app.tool("race_view")
        if not view["shown"] or view["loading"] or view["ticks"] <= 0:
            return
        image = self.desk.window_image()
        scale = self.desk.scale
        x0, y0 = round(view["x"] * scale), round(view["y"] * scale)
        crop = image[y0:y0 + round(view["height"] * scale), x0:x0 + round(view["width"] * scale)]
        gray = crop.mean(axis=2)
        if gray.std() < 6 or (gray < 12).mean() > 0.9:
            self.find("race view", "the race view shows nothing (blank or black)", why)
            return
        cameras = {item.get("name"): item for item in self.desk.items(type="Button") if item.get("highlighted")}
        if view["car_hidden_by_camera"]:
            return  # the internal camera: from inside the car
        if "freeCameraButton" in cameras and not why.startswith("camera Free"):
            return  # (a free camera stays where it was put: the car may leave it, as it should)
        car = view.get("car") or {}
        if not car.get("in_front"):
            self.find("car not in sight", "the car is behind the camera", f'{why}; camera {sorted(cameras)}')
            return
        box = (car["x"], car["y"], car["x"] + car["width"], car["y"] + car["height"])
        inside = (max(box[0], view["x"]), max(box[1], view["y"]),
                  min(box[2], view["x"] + view["width"]), min(box[3], view["y"] + view["height"]))
        area = car["width"] * car["height"]
        shown_area = max(0, inside[2] - inside[0]) * max(0, inside[3] - inside[1])
        # (a car close to the camera may be larger than the view: in sight when it fills much of it)
        if area <= 0 or shown_area < 0.5 * min(area, view["width"] * view["height"]) or \
                car["in_front"] < car["corners"]:
            self.find("car not in sight", "the car is outside the race view",
                      f'{why}; camera {sorted(cameras)}; car box {[round(v) for v in box]}')
            return
        # in sight for a person: not behind the floating panels over the race view
        panels = [item for item in self.desk.items(type="DockPanel") if item["text"] != "Race view"
                  and item["x"] < inside[2] and item["x"] + item["width"] > inside[0]
                  and item["y"] < inside[3] and item["y"] + item["height"] > inside[1]]
        if panels:
            covered = np.zeros((max(1, round(inside[3] - inside[1])), max(1, round(inside[2] - inside[0]))), bool)
            for panel in panels:
                covered[max(0, round(panel["y"] - inside[1])):max(0, round(panel["y"] + panel["height"] - inside[1])),
                        max(0, round(panel["x"] - inside[0])):max(0, round(panel["x"] + panel["width"] - inside[0]))] = True
            if covered.mean() > 0.5:
                self.find("car not in sight", "the car is behind panels over the race view",
                          f'{why}; {covered.mean():.0%} covered by {sorted({p["text"] for p in panels})}')
                return
        # drawn: hide the car's layer (Graphics > Runs, as a person would) and see what changes, then show it again
        shown = [item["text"] for item in self.desk.items(name="runSelector")]
        game_car = [item for item in self.desk.items(text="Game car for the selected run", exact=True,
                                                     type="CheckBox") if item["reaches"] and item.get("checked")]
        if game_car:
            # (until In-game's first frame of the map, the Simplified map and ForeverTAS's car stand in)
            if not view["module_image"] and self.wait_for(
                    lambda: self.desk.app.tool("race_view")["module_image"], 30, 0.2) is None:
                self.find("render mode", "In-game did not show the map within 30 s", why)
                return
            if view["module_image"]:
                self.look_game_car(game_car[0], inside, scale, why)
            return
        try:
            toggle = self.car_layer_toggle(shown[0] if shown else "Inputs")
        except DeskError:
            return
        if toggle["text"] == "Show layer":
            if not self.undone_since_look:
                self.find("car not drawn", "the car's layer is off (nothing in this session turned it off)", why)
            # (undo takes layer clicks back too: the look's own "show" undone)
            self.click_item(toggle)
            self.undone_since_look = False
            return
        self.undone_since_look = False
        before = self.still_image()
        if before is None:
            return  # (the view keeps changing: a search's new bests, an animation)
        self.click_item(toggle)
        time.sleep(0.4)
        hidden = self.still_image()
        if hidden is None:
            hidden = self.desk.window_image()
        time.sleep(0.4)  # (a second click this soon would be a double click)
        self.click_item(self.car_layer_toggle(shown[0] if shown else "Inputs"))
        if self.wait_for(lambda: self.car_layer_toggle(shown[0] if shown else "Inputs")["text"] == "Hide layer",
                         1.5) is None:
            self.find("car not drawn", "the car's eye button did not show the car again", why)
            self.click_item(self.car_layer_toggle(shown[0] if shown else "Inputs"))  # (as found, for what follows)
            return
        time.sleep(0.4)
        after = self.still_image()
        if after is None:
            return
        # (a new best shown or a time change meanwhile moves the car: nothing to compare then)
        moved = self.desk.app.tool("race_view")
        if moved["time_ms"] != view["time_ms"] or any(abs((moved.get("car") or {}).get(key, 1e9) - car[key]) > 2
                                                       for key in ("x", "y", "width", "height")):
            return
        sx0, sy0, sx1, sy1 = (round(value * scale) for value in inside)
        changed = (np.abs(before[sy0:sy1, sx0:sx1].astype(int) - hidden[sy0:sy1, sx0:sx1].astype(int)).max(axis=2)
                   > 24).mean()
        back = (np.abs(before[sy0:sy1, sx0:sx1].astype(int) - after[sy0:sy1, sx0:sx1].astype(int)).max(axis=2)
                > 24).mean()
        changed_pixels = changed * max(1, (sx1 - sx0) * (sy1 - sy0))
        if changed < 0.2 and changed_pixels < 1500 * scale * scale:
            self.find("car not drawn", "the car is not drawn where it is (hiding it changes nothing there)",
                      f"{why}; {changed:.0%} of its box changed")
        elif back > 0.1:
            self.find("car not drawn", "the car did not come back after showing its layer again",
                      f"{why}; {back:.0%} of its box differs")

    def look_game_car(self, switch, inside, scale, why):
        """In-game: the selected run's car is the game's own, drawn by the In-game renderer; its switch hides it."""
        before = self.still_image()
        if before is None:
            return
        self.click_item(switch)
        self.settle()
        time.sleep(0.4)
        hidden = self.still_image()
        time.sleep(0.4)
        self.click_item(switch)
        self.settle()
        time.sleep(0.4)
        after = self.still_image()
        if hidden is None or after is None:
            return
        sx0, sy0, sx1, sy1 = (round(value * scale) for value in inside)
        diff = lambda a, b: (np.abs(a[sy0:sy1, sx0:sx1].astype(int) - b[sy0:sy1, sx0:sx1].astype(int)).max(axis=2)
                             > 24)
        changed, back = diff(before, hidden), diff(before, after)
        if changed.mean() < 0.2 and changed.sum() < 1500 * scale * scale:
            self.find("car not drawn", "In-game: the game car is not drawn where the run is", f"{why}; "
                      f"{changed.mean():.0%} of its box changed")
        elif back.mean() > 0.1:
            self.find("car not drawn", "In-game: the game car did not come back", f"{why}; {back.mean():.0%} differs")

    def still_image(self, timeout=2.0):
        """The window once two looks 150 ms apart show the same (None if it keeps changing)."""
        deadline = time.monotonic() + timeout
        last = self.desk.window_image()
        while time.monotonic() < deadline:
            time.sleep(0.15)
            image = self.desk.window_image()
            if image.shape == last.shape and np.array_equal(image, last):
                return image
            last = image
        return None

    def car_layer_toggle(self, run):
        """The eye button of RUN's car in Graphics > Runs (opening that panel and tab when needed)."""
        runs = self.tabs_named("Runs")
        if not runs:
            tab = self.tabs_named("Graphics")
            if not tab:
                raise DeskError("no Graphics panel")
            self.click_item(tab[0])
            time.sleep(0.3)
            runs = self.tabs_named("Runs")
            if not runs:
                raise DeskError("no Runs tab")
        if not runs[0].get("checked"):
            self.click_item(runs[0])
            time.sleep(0.3)
        # (the label with an eye on its own line: the layer editor below has the same title)
        eyes = [item for item in self.desk.items(type="IconButton") if item["reaches"]
                and item["text"] in ("Hide layer", "Show layer")]
        for row in self.desk.items(text=f"{run} car", exact=True, all=True):
            middle = row["y"] + row["height"] / 2
            toggles = [eye for eye in eyes if abs(eye["y"] + eye["height"] / 2 - middle) < 8]
            if toggles:
                return toggles[0]
        raise DeskError(f"no layer row {run} car with its eye (scrolled away?)")

    # ---- moves
    def moves(self):
        search = self.search()
        tabs = self.tabs()
        has_map = bool(self.status().get("scenario_path"))
        running = search["running"]
        moves = [("look", 3), ("panel tab", 2), ("camera", 2 if has_map else 0), ("wait", 3 if running else 1),
                 ("start search", 4 if has_map and not running and self.status()["can_start"] else 0),
                 ("stop search", 4 if running else 0),
                 ("keep best", 3 if not running and self.desk.app.tool("get_status", {"include_inputs": True})
                  .get("best_script", "").strip() else 0),
                 ("evaluate base", 1 if has_map and not running else 0),
                 ("new tab with a replay", 1 if len(tabs) < 4 else 0),
                 ("open a replay here", 1 if not running else 0),
                 ("switch tab", 2 if len(tabs) > 1 else 0),
                 ("close tab", 1 if len(tabs) > 1 else 0),
                 ("play", 2 if has_map else 0), ("scrub", 2 if has_map else 0),
                 ("undo", 1), ("redo", 1),
                 ("devices", 1 if has_map and not running else 0),
                 ("render mode", 1 if has_map else 0),
                 ("use the shown run as base", 1 if has_map and not running else 0),
                 ("type a base input", 1 if has_map and not running else 0),
                 ("change target", 1 if has_map and not running else 0),
                 ("pick a history row", 1 if has_map else 0),
                 ("drive", 2 if has_map and not running else 0),
                 ("restart the app", 1 if time.monotonic() - self.last_restart > 60 else 0)]
        if not has_map:
            moves.append(("open a replay here", 6))
        names = [name for name, weight in moves if weight > 0]
        weights = [weight for name, weight in moves if weight > 0]
        return self.rng.choices(names, weights)[0]

    def move_look(self):
        self.look("a look")

    def move_wait(self):
        time.sleep(self.rng.uniform(1, 6))

    def move_panel_tab(self):
        names = {"Base", "Target", "Passes", "Search", "Code", "Results", "History", "Inputs", "Driven runs",
                 "Graphics", "TASes", "Runs", "Overlays", "Targets"}
        tabs = [item for item in self.tabs_named() if item["text"] in names]
        if not tabs:
            return
        tab = self.rng.choice(tabs)
        self.click_item(tab)
        self.settle()
        if self.wait_for(lambda: any(item.get("checked") for item in self.tabs_named(tab["text"])), 1) is None:
            self.find("no response", f'clicking the panel tab "{tab["text"]}" did not select it')

    def move_camera(self):
        names = ["freeCameraButton", "orbitalCameraButton", "Far", "Near", "Internal"]
        choice = self.rng.choice(names)
        query = {"name": choice} if choice.endswith("Button") else {"text": choice, "exact": True, "type": "Button"}
        shown = self.desk.items(**query)
        if not shown:
            return  # the Camera panel is closed
        if not any(item["reaches"] for item in shown):
            if not self.blocked():
                self.find("layout", f'the camera button "{shown[0]["text"]}" is covered by another panel')
            return
        button = next(item for item in shown if item["reaches"])
        self.click_item(button)
        self.settle()
        time.sleep(0.3)
        found = [item for item in self.desk.items(type="Button") if item["text"] == button["text"]]
        if found and not found[0].get("highlighted"):
            self.find("no response", f'the camera button "{button["text"]}" did not light up')
        self.look(f'camera {button["text"]}')

    def results_button(self, name):
        """A button of the Results panel, showing that panel's Results tab first when needed."""
        if not any(item["reaches"] for item in self.desk.items(name=name)):
            tab = self.tabs_named("Results")
            if tab:
                self.click_item(tab[0])
                time.sleep(0.3)
        return self.item(name)

    def move_start_search(self):
        self.click_item(self.results_button("startSearchButton"))
        took = self.wait_for(lambda: self.search()["running"], START_BUDGET_MS / 1000 * 3)
        if took is None:
            self.find("search", "Start did not start a search", self.search().get("status_text", ""))
            return
        if took > START_BUDGET_MS:
            self.find("slow", f"Start took over {START_BUDGET_MS} ms to start the search", f"{took:.0f} ms")

    def move_stop_search(self):
        self.click_item(self.results_button("stopSearchButton"))
        took = self.wait_for(lambda: not self.search()["running"], 30)
        if took is None:
            self.find("slow stop", "the search did not stop within 30 s of Stop")
        elif took > STOP_BUDGET_MS:
            self.find("slow stop", f"Stop took over {STOP_BUDGET_MS} ms", f"{took:.0f} ms")
        self.look("after Stop")

    def move_keep_best(self):
        status = self.desk.app.tool("get_status", {"include_inputs": True})
        best = status.get("best_script", "")
        self.results_button("startSearchButton")
        keep = [item for item in self.desk.items(name="keepInputsButton") if item["reaches"]]
        if not keep:
            return
        if not keep[0]["enabled"]:
            if best.strip() and best.strip() != status.get("base_script", "").strip():
                self.find("keep", "Keep is disabled while the best differs from the base")
            return
        self.click_item(keep[0])
        took = self.wait_for(lambda: self.desk.app.tool("get_status", {"include_inputs": True})
                             .get("base_script", "").strip() == best.strip(), 3)
        if best.strip() and took is None:
            self.find("keep", "Keep did not make the best inputs the base")
        self.look("after Keep")

    def move_evaluate_base(self):
        self.click_item(self.results_button("evaluateBaseButton"))
        if self.wait_for(lambda: self.status()["base_evaluation"].get("text"), 20) is None:
            self.find("evaluate", "Evaluate base showed no result within 20 s")

    def open_replay(self, replay):
        tabs_before = len(self.tabs())
        path_before = self.status().get("scenario_path") or ""
        self.desk.key("ctrl+o")
        if not self.desk.choose_file(replay):
            self.find("dialog", "the file dialog opened as a window of its own, not over the app's window")
        # with a map already open, the app asks where the replay goes
        new_tab = False
        # (it asks, or opens it at once: the shown path changes)
        if self.wait_for(lambda: any(item["reaches"] for item in self.desk.items(name="openRunConfirm"))
                         or (self.status().get("scenario_path") or "") != path_before, 6) and \
                any(item["reaches"] for item in self.desk.items(name="openRunConfirm")):
            choices = [item for item in self.desk.items(name="openInNewTab") + self.desk.items(name="openInThisTab")
                       if item["reaches"] and item["enabled"]]
            if choices:
                choice = self.rng.choice(choices)
                new_tab = choice["name"] == "openInNewTab"
                self.click_item(choice)
                time.sleep(0.2)
            self.click_item(self.item("openRunConfirm"))
            if new_tab and self.wait_for(lambda: len(self.tabs()) == tabs_before + 1, 5) is None:
                self.find("open", "Open in a new tab did not open a tab")
        if self.wait_for(lambda: Path(self.status().get("scenario_path") or "/").name == replay.name, 20) is None:
            self.find("open", f"the replay {replay.name} did not open within 20 s")
            return
        if self.wait_for(lambda: not self.desk.app.tool("race_view")["loading"], 30) is None:
            self.find("open", f"the race view was still loading {replay.name} after 30 s")
        time.sleep(0.5)
        if self.args.devices and sorted(self.used_devices()) != sorted(self.args.devices.split(",")):
            self.pick_devices(self.args.devices.split(","))
        self.look(f"opened {replay.name}")

    def move_new_tab_with_a_replay(self):
        count = len(self.tabs())
        self.desk.key("ctrl+t")
        if self.wait_for(lambda: len(self.tabs()) == count + 1, 3) is None:
            self.find("tabs", "Ctrl+T did not open a tab")
            return
        self.open_replay(self.rng.choice(self.replays))

    def move_open_a_replay_here(self):
        self.open_replay(self.rng.choice(self.replays))

    def tab_labels(self):
        new_tab = self.item("newTabButton")
        return [item for item in self.desk.items(type="Label") if item["reaches"] and item["text"]
                and abs(item["y"] + item["height"] / 2 - (new_tab["y"] + new_tab["height"] / 2)) < 12]

    def move_switch_tab(self):
        tabs = self.tabs()
        shown = next(tab for tab in tabs if tab["shown"])
        others = [label for label in self.tab_labels() if label["text"] != shown["name"]]
        if not others:
            return
        label = self.rng.choice(others)
        self.click_item(label)
        took = self.wait_for(lambda: next(tab for tab in self.tabs() if tab["shown"])["name"] == label["text"], 2)
        if took is None:
            self.find("tabs", f'clicking the tab "{label["text"]}" did not show it')
            return
        tab = next(tab for tab in self.tabs() if tab["shown"])
        if Path(self.status().get("scenario_path") or "/") != Path(tab["scenario_path"] or "/"):
            self.find("tabs", "after switching tabs, the shown setup is another tab's",
                      f'{self.status().get("scenario_path")} vs {tab["scenario_path"]}')
        time.sleep(0.4)
        self.look(f'switched to tab {label["text"]}')

    def move_close_tab(self):
        count = len(self.tabs())
        closes = [item for item in self.desk.items(name="tabCloseButton") if item["reaches"]]
        if not closes:
            return
        self.click_item(self.rng.choice(closes))
        # a tab with something unsaved or running asks first
        closed = self.wait_for(lambda: len(self.tabs()) == count - 1, 1)
        if closed is None and self.blocked():
            answer = "Cancel" if self.rng.random() < 0.2 else "Close tab"
            buttons = [item for item in self.desk.items(text=answer, exact=True, type="Button") if item["reaches"]]
            if not buttons:
                return
            self.click_item(buttons[0])
            if answer == "Cancel":
                return
            closed = self.wait_for(lambda: len(self.tabs()) == count - 1, 3)
        if closed is None:
            self.find("tabs", "the tab's close button did not close it")

    def move_play(self):
        if not self.enabled("playPauseButton"):
            return
        button = self.item("playPauseButton")
        if not self.on_screen(button):
            self.find("layout", "Play is out of sight (the window reaches beyond the screen's free area)")
            return
        before = self.desk.app.tool("race_view")["time_ms"]
        self.click_item(button)
        time.sleep(0.4)
        first = self.desk.window_image()
        time.sleep(0.6)
        second = self.desk.window_image()
        now = self.desk.app.tool("race_view")
        # (the run may end while it plays: playing stops there by itself)
        ended = now["time_ms"] >= now["duration_ms"]
        if now["time_ms"] == before and before < now["duration_ms"]:
            self.find("playback", "Play did not move the time")
        elif np.array_equal(first, second) and not ended:
            self.find("playback", "the window did not change while playing")
        if not now["playing"]:
            if not ended:
                self.find("playback", "playing stopped before the end of the run")
            self.look("played to the end")
            return
        self.click_item(self.item("playPauseButton"))
        self.settle()
        time.sleep(0.3)
        paused = self.desk.app.tool("race_view")
        time.sleep(0.4)
        if self.desk.app.tool("race_view")["time_ms"] != paused["time_ms"]:
            if paused["time_ms"] < now["time_ms"]:
                # (it reached the end just before the click, which played it again from the start)
                self.click_item(self.item("playPauseButton"))
                self.settle()
            else:
                self.find("playback", "Pause did not stop the playback")
        self.look("paused while playing")

    def move_scrub(self):
        timeline = [item for item in self.desk.items(type="RaceTimelineItem") if item["reaches"]]
        if not timeline or self.desk.app.tool("race_view")["duration_ms"] <= 0:
            return  # (no run to move along: the Code panel's reference engine starting, a map loading)
        area = timeline[0]
        before = self.desk.app.tool("race_view")["time_ms"]
        x = area["x"] + area["width"] * self.rng.uniform(0.3, 0.7)
        y0 = area["y"] + area["height"] * self.rng.uniform(0.2, 0.8)
        y1 = min(area["y"] + area["height"] - 4, max(area["y"] + 4, y0 + self.rng.uniform(-120, 120)))
        self.desk.drag(x, y0, x, y1, ms=400)
        time.sleep(0.3)
        if self.desk.app.tool("race_view")["time_ms"] == before:
            # (at an end of the run, one of the two ways cannot move: the other must)
            self.desk.drag(x, y1, x, y0 - (y1 - y0), ms=400)
            time.sleep(0.3)
            if self.desk.app.tool("race_view")["time_ms"] == before:
                view = self.desk.app.tool("race_view")
                self.find("timeline", "dragging on the timeline did not move the time, either way",
                          f'at {view["time_ms"]} ms of {view["duration_ms"]}, {view["status"]}')
        self.look("after scrubbing")

    def scrolled_to(self, name, below):
        """The item NAME, scrolling the panel under the tab BELOW with the wheel until it shows, as a person looks
        for something below the fold."""
        for attempt in range(12):
            found = [item for item in self.desk.items(name=name) if item["reaches"] and self.on_screen(item)]
            if found:
                return found[0]
            self.desk.wheel(below["x"] + below["width"] / 2, below["y"] + 160, 3 if attempt < 8 else -6)
            time.sleep(0.25)
        raise DeskError(f"{name} not found under the {below['text']} tab, even scrolling")

    def on_screen(self, item):
        """Whether a person can see the item: inside the window's part of the screen (not under a taskbar)."""
        visible = getattr(self.desk, "visible_window_height", None)
        return visible is None or item["y"] + item["height"] / 2 < visible()

    def choose(self, combo_name, label, below=None):
        """Picks LABEL in the combo box COMBO_NAME, as a person does: open it, click the entry."""
        self.click_item(self.scrolled_to(combo_name, below) if below else self.item(combo_name))
        time.sleep(0.4)
        entries = [item for item in self.desk.items(text=label, exact=True) if item["reaches"]
                   and "Delegate" in item["type"]]
        if not entries:
            self.desk.key("Escape")
            raise DeskError(f'no entry "{label}" in {combo_name}')
        self.click_item(entries[0])
        time.sleep(0.3)

    def used_devices(self):
        return [device["id"] for device in self.status()["configuration"]["devices"] if device["used"]]

    def pick_devices(self, ids):
        """Ticks the devices IDS under Search > Devices and unticks the others, as a person does: a click on each
        row's tick that is not as wanted."""
        devices = {device["id"]: device for device in self.status()["configuration"]["devices"]}
        missing = [id for id in ids if id not in devices or not devices[id]["available"]]
        if missing:
            self.find("devices", f"the device {', '.join(missing)} is not available")
            return
        tab = self.tabs_named("Search")
        if not tab:
            raise DeskError("no Search tab")
        self.click_item(tab[0])
        self.settle()
        time.sleep(0.3)
        for id, device in devices.items():
            if device["used"] != (id in ids):
                self.click_item(self.scrolled_to(f"searchDeviceCheck_{id}", tab[0]))
                time.sleep(0.2)
        if self.wait_for(lambda: sorted(self.used_devices()) == sorted(ids), 2) is None:
            self.find("devices", f"ticking {', '.join(ids)} left {', '.join(self.used_devices())} ticked")

    def move_devices(self):
        available = [device["id"] for device in self.status()["configuration"]["devices"] if device["available"]]
        chosen = [id for id in available if self.rng.random() < 0.5] or [self.rng.choice(available)]
        self.pick_devices(chosen)

    def move_render_mode(self):
        tab = self.tabs_named("Graphics")
        if tab:
            self.click_item(tab[0])
            time.sleep(0.3)
        modes = ["Neutral", "Simplified", "In-game", "Wireframe", "High Contrast", "Collision"]
        mode = self.rng.choice(modes)
        try:
            self.choose("renderModeSelector", mode)
        except DeskError:
            return  # (In-game only with the render module)
        if self.wait_for(lambda: not self.desk.app.tool("race_view")["loading"], 30) is None:
            self.find("render mode", f"the race view was still loading 30 s after choosing {mode}")
        time.sleep(1.0)
        self.look(f"render mode {mode}")

    def panel_item(self, tab_text, name):
        """A control of a panel's tab, showing that tab first when needed."""
        if not any(item["reaches"] for item in self.desk.items(name=name)):
            tab = self.tabs_named(tab_text)
            if tab:
                self.click_item(tab[0])
                self.settle()
                time.sleep(0.3)
        return self.item(name)

    def move_use_the_shown_run_as_base(self):
        button = self.panel_item("Base", "copyCurrentRaceInputsButton")
        if not button["enabled"]:
            return
        self.click_item(button)
        self.settle()
        time.sleep(0.5)
        error = self.status().get("base_script_error")
        if error:
            self.find("base", "the shown run's inputs, used as base, are refused", error[:140])

    def move_type_a_base_input(self):
        area = self.panel_item("Base", "baseInputScriptTextArea")
        before = self.status()["base_script_lines"]
        self.click_item(area)
        self.desk.key("ctrl+End")
        self.desk.key("Return")
        self.desk.type(f"{self.rng.uniform(0.1, 3.0):.2f} steer {self.rng.randrange(-65536, 65537)}")
        self.settle()
        # (the base takes the text when its editor lets go of the keyboard: here, for Evaluate base)
        self.move_evaluate_base()
        status = self.status()
        if status.get("base_script_error"):
            self.find("base", "an input line typed in the base was refused", status["base_script_error"][:140])
        elif status["base_script_lines"] == before:
            self.find("base", "an input line typed in the base did not reach it, even evaluated")

    def move_change_target(self):
        tab = self.tabs_named("Target")
        if not tab:
            return
        self.click_item(tab[0])
        self.settle()
        time.sleep(0.3)
        before = self.status()["configuration"]["target"]["id"]
        labels = ["Speed", "Finish time", "Checkpoint time", "Stunt points"]
        shown = [item for item in self.desk.items() if item["reaches"] and item["text"] in labels
                 and item["enabled"] and item.get("name", "").startswith("evaluationTargetIcon")
                 and not item.get("checked")]
        if not shown:
            return
        choice = self.rng.choice(shown)
        self.click_item(choice)
        self.settle()
        time.sleep(0.3)
        after = self.status()["configuration"]["target"]["id"]
        if after == before and not any(item.get("checked") for item in self.desk.items(text=choice["text"], exact=True)):
            self.find("target", f'clicking the target "{choice["text"]}" did not choose it', f"still {before}")

    def move_pick_a_history_row(self):
        tab = self.tabs_named("History")
        if tab:
            self.click_item(tab[0])
            self.settle()
            time.sleep(0.3)
        rows = [item for item in self.desk.items() if item.get("name", "").startswith("historyRow_") and item["reaches"]]
        if not rows:
            return
        self.click_item(self.rng.choice(rows))
        self.settle()
        time.sleep(0.8)
        self.look("picked a History row")

    def move_drive(self):
        """Takes the car over as a person drives it: the race view clicked, Space to play, the arrows held."""
        cameras = {item.get("name") for item in self.desk.items(type="Button") if item.get("highlighted")}
        if "freeCameraButton" in cameras:
            return  # (the arrows move a free camera)
        view = self.desk.app.tool("race_view")
        if not view["shown"] or view["ticks"] <= 0:
            return
        self.desk.click(view["x"] + view["width"] * 0.5, view["y"] + view["height"] * 0.6)
        self.settle()
        self.desk.key("space")
        time.sleep(0.6)
        started = time.monotonic()
        self.desk.hold("Up", True)
        try:
            for _ in range(self.rng.randint(3, 7)):
                time.sleep(self.rng.uniform(0.2, 0.6))
                steer = self.rng.choice(["Left", "Right", None])
                if steer:
                    self.desk.hold(steer, True)
                    time.sleep(self.rng.uniform(0.1, 0.5))
                    self.desk.hold(steer, False)
        finally:
            self.desk.hold("Up", False)
        drove = time.monotonic() - started
        ms = self.responds()
        self.desk.key("space")
        self.settle()
        time.sleep(1.2)   # (the driven run becomes an attempt: the run shown and its time change once more)
        self.settle()
        status = self.desk.app.tool("race_view")["status"]
        if "failed" in status.lower():
            self.find("drive", "driving the car failed", status[:140])
        self.look(f"after driving {drove:.1f} s")
        return ms

    def move_undo(self):
        self.undone_since_look = True
        self.desk.key("ctrl+z")
        time.sleep(0.3)

    def move_redo(self):
        self.undone_since_look = True
        self.desk.key("ctrl+shift+z")
        time.sleep(0.3)

    def move_restart_the_app(self):
        before = [(tab["name"], Path(tab["scenario_path"] or "/").name) for tab in self.tabs()]
        running = self.search()["running"]
        started = time.monotonic()
        try:
            self.desk.close_app(timeout=20)
        except DeskError as error:
            self.find("close", str(error), "searching" if running else "")
            self.desk.app_process.wait(10)
        took = (time.monotonic() - started) * 1000
        if took > 3000:
            self.find("slow close", "closing the window took over 3 s", f"{took:.0f} ms" + (" (searching)" if running else ""))
        self.read_log()
        closed = self.log_file and "=== ForeverTAS closed normally" in Path(self.log_file).read_text(errors="replace")
        if not closed:
            self.find("close", "the app did not close normally")
        self.last_restart = time.monotonic()
        self.launch()
        after = [(tab["name"], Path(tab["scenario_path"] or "/").name) for tab in self.tabs()]
        if after != before:
            self.find("restart", "the reopened app does not have the same tabs", f"{before} -> {after}")
        if self.wait_for(lambda: not self.desk.app.tool("race_view")["loading"], 30) is not None:
            time.sleep(0.5)
            self.look("after reopening")

    # ---- the session
    def run(self):
        self.desk.start()
        self.desk.fresh_profile(self.home, {"paths/packsDirectory": self.args.packs})
        steps_file = open(self.out / "steps.jsonl", "w")
        deadline = time.monotonic() + self.args.minutes * 60
        try:
            self.launch()
            while time.monotonic() < deadline:
                self.step_index += 1
                move = self.moves()
                started = time.monotonic()
                self.move_started = started
                self.steps.append({"step": self.step_index, "move": move})
                print(f"{self.step_index:4d} {move}", flush=True)
                try:
                    getattr(self, "move_" + move.replace(" ", "_"))()
                except TimeoutError:
                    self.recover_from_hang(move)
                except DeskError as error:
                    if self.desk.app_process.poll() is not None:
                        self.find("crash", f"the app ended ({self.desk.app_process.returncode}) during {move}")
                        self.read_log()
                        self.launch()
                    else:
                        self.find("driver", f"{move}: {error}")
                except Exception:  # noqa: BLE001
                    self.find("driver", f"{move}: {traceback.format_exc(limit=3).splitlines()[-1]}")
                if self.desk.app_process.poll() is not None:
                    self.find("crash", f"the app ended ({self.desk.app_process.returncode}) after {move}")
                    self.read_log()
                    self.launch()
                try:
                    self.close_left_dialogs(move)
                    ping = self.responds()
                except TimeoutError:
                    self.recover_from_hang(move)
                    ping = 0
                self.read_log()
                self.steps[-1].update(ms=round((time.monotonic() - started) * 1000), ping=round(ping))
                steps_file.write(json.dumps(self.steps[-1]) + "\n")
                steps_file.flush()
            if self.search()["running"]:
                self.move_stop_search()
            self.desk.close_app()
            self.read_log()
        finally:
            self.desk.stop()
            self.report()
        return 1 if self.findings else 0

    def recover_from_hang(self, move):
        """The app stopped answering: a finding, its log (the app tells a freeze still going on after 10 s, with
        every thread's stack), and the app started again. Not when the machine itself stopped: the app is asked
        again first."""
        if self.pauses.since(self.move_started):
            try:
                self.desk.app.request("ping", {}, timeout=30)
                return
            except TimeoutError:
                pass
        self.find("hang", f"the app stopped answering during {move}")
        time.sleep(12)
        self.read_log()
        if os.name == "nt":
            self.desk.app_process.kill()
        else:
            try:
                os.killpg(self.desk.app_process.pid, signal.SIGKILL)
            except OSError:
                pass
        self.desk.app_process.wait(10)
        self.launch()

    def report(self):
        order = ["crash", "hang", "close", "lost GPU device", "failure", "car not drawn", "car not in sight", "race view",
                 "slow stop", "slow close", "slow", "slow window", "freeze", "search", "keep", "tabs", "restart",
                 "open", "dialog", "layout", "devices", "render mode", "playback", "timeline", "evaluate", "no response", "flood", "Qt warning", "refused",
                 "unclosed", "driver"]
        found = sorted(self.findings.values(), key=lambda f: (order.index(f["kind"]) if f["kind"] in order else 99,
                                                             f["step"]))
        lines = [f"session seed {self.args.seed}, {self.step_index} moves, {len(found)} finding(s)"]
        count, seconds = self.pauses.total()
        if count:
            lines.append(f"the machine itself stopped {count} time(s), {seconds:.0f} s in all: "
                         "freezes and slow moves then are not counted")
        for entry in found:
            lines.append(f'[{entry["kind"]}] {entry["what"]}' + (f' ({entry["detail"]})' if entry["detail"] else "")
                         + (f' x{entry["count"]}' if entry["count"] > 1 else "")
                         + f'  first at move {entry["step"]}' + (f', {entry["shot"]}' if entry.get("shot") else ""))
            lines.append("    after: " + " > ".join(entry["moves"]))
        text = "\n".join(lines) + "\n"
        (self.out / "report.txt").write_text(text)
        print(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--app", required=True, help="the app's command line")
    parser.add_argument("--packs", required=True)
    parser.add_argument("--replays", required=True, help="comma-separated replay files")
    parser.add_argument("--out", required=True)
    parser.add_argument("--minutes", type=float, default=5)
    parser.add_argument("--seed", type=int, default=random.randrange(1 << 30))
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--env", action="append", default=[], help="NAME=VALUE for the app (modules' folders...)")
    parser.add_argument("--devices", help="the devices to tick in each new tab (ids: cpu,cuda,hip,remote)")
    parser.add_argument("--desktop", choices=["wayland", "kde", "x11"], default="wayland",
                        help="Linux: sway, KDE (KWin) or X11")
    parser.add_argument("--drm", action="store_true", help="KDE: KWin draws on the GPU")
    parser.add_argument("--x-server", help="X11: the server command (default: Xvfb, no GPU)")
    parser.add_argument("--helpers", help="the folder with desk_input (tests/session/linux/build.sh)")
    args = parser.parse_args()
    print(f"seed {args.seed}", flush=True)
    sys.exit(Session(args).run())


if __name__ == "__main__":
    main()
