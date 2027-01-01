#!/usr/bin/env python3
"""The interface scales with the window, on a real desktop: one window size always shows one layout.

Usage: window_sizes.py /path/to/ForeverTAS /path/to/new-evidence-dir

Opens a replay (FTQA_REPLAY, FTQA_PACKS) in the first start's layout, resizes the window through a list of sizes
several times, maximizes and restores it, restarts the app in a small and in a large window, and checks that each
size shows every panel at the same place as the first time, drawn at the scale of that size. Screenshots go to the
evidence evidence directory, one per size. Needs what desk.py's XDesk needs, and ImageMagick.
"""
import json
import os
import subprocess
import sys
import time
from pathlib import Path

from desk import XDesk

REFERENCE = (1420, 820)
SMALLEST = 0.7
# the desktop's own maximize and close, on keys
OPENBOX = """<?xml version="1.0"?><openbox_config xmlns="http://openbox.org/3.4/rc"><keyboard>
<keybind key="W-m"><action name="ToggleMaximize"/></keybind>
<keybind key="W-q"><action name="Close"/></keybind></keyboard></openbox_config>"""
SIZES = ((1240, 650), (1280, 800), (1420, 820), (1920, 1080), (2560, 1440))


def scale_at(width, height):
    return max(SMALLEST, min(1.0, width / REFERENCE[0], height / REFERENCE[1]))


def main():
    app, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    out.mkdir(parents=True, exist_ok=False)
    display = next(f":{i}" for i in range(260, 300) if not Path(f"/tmp/.X11-unix/X{i}").exists())
    desk = XDesk(out, width=2600, height=1500, display=display)
    desk.env.update(QT_QUICK_BACKEND="software", QSG_RHI_BACKEND="software", LIBGL_ALWAYS_SOFTWARE="1",
                    PULSE_SERVER=f"unix:{desk.runtime}/no-audio")
    config = out / "config/openbox/rc.xml"
    config.parent.mkdir(parents=True)
    config.write_text(OPENBOX)
    desk.env["XDG_CONFIG_HOME"] = str(out / "config")
    seen, failures = {}, []

    def places():
        """Every shown panel's rectangle in the window, once nothing moves any more."""
        last, deadline = None, time.monotonic() + 8
        while True:
            now = {item["name"]: tuple(round(item[key], 1) for key in ("x", "y", "width", "height"))
                   for item in desk.items(type="DockPanel", limit=200) if "name" in item}
            if now and now == last:
                return now
            if time.monotonic() > deadline:
                raise RuntimeError(f"the panels keep moving: {now}")
            last = now
            time.sleep(0.4)

    def check(label, size=None):
        window = desk.window()
        width, height = window["width"], window["height"]
        if size and (width, height) != size:
            failures.append(f"{label}: the window is {width}x{height}")
        now = places()
        # (a docked column is as wide in the interface's own pixels in every window)
        column = now["inputsPanel"][2] / scale_at(width, height)
        first = next(iter(seen.values()), now)["inputsPanel"][2]
        if abs(column - first) > 1.5:
            failures.append(f"{label}: Inputs is drawn {column:.1f} wide instead of {first} in a {width}x{height} window")
        key = f"{width}x{height}"
        if key not in seen:
            seen[key] = now
            with (out / f"{key}.png").open("wb") as file:
                subprocess.run(["import", "-window", desk.window_id(), "png:-"], env=desk.env, stdout=file, check=True)
        else:
            moved = {name: (seen[key].get(name), now.get(name)) for name in seen[key].keys() | now.keys()
                     if seen[key].get(name) is None or now.get(name) is None or
                     max(abs(a - b) for a, b in zip(seen[key][name], now[name])) > 0.6}
            if moved:
                failures.append(f"{label}: {key} shows another layout than before: {moved}")
        print(f"{label}: {key}, scale {scale_at(width, height):.3f}, {len(now)} panels", flush=True)

    def resize(size):
        desk.xdotool("windowsize", "--sync", desk.window_id(), *map(str, size))
        time.sleep(0.3)

    def key(name):
        desk.xdotool("windowactivate", "--sync", desk.window_id())
        desk.xdotool("key", name)
        time.sleep(0.6)

    def launch(size):
        desk.width, desk.height = size   # (launch gives the window this size)
        desk.launch([str(app)], out / "home")
        for later in desk.items(name="guideOfferLater"):
            desk.click(later["x"] + later["width"] / 2, later["y"] + later["height"] / 2)
        desk.app.tool("load_scenario", {"path": os.environ["FTQA_REPLAY"], "packs_directory": os.environ["FTQA_PACKS"],
                                        "extract_inputs": False}, timeout=120)
        time.sleep(1)

    try:
        desk.start()
        launch(REFERENCE)
        check("first start", REFERENCE)
        for turn, sizes in enumerate((SIZES, SIZES[::-1], SIZES[1::2] + SIZES[::2])):
            for size in sizes:
                resize(size)
                check(f"resize, round {turn + 1}", size)
        resize(SIZES[0])
        for turn in range(2):
            key("super+m")
            if desk.window()["width"] <= SIZES[-1][0]:
                failures.append("the window was not maximized")
            check("maximized")
            key("super+m")
            check("restored", SIZES[0])
        for size in (SIZES[0], SIZES[-1]):
            resize(size)
            time.sleep(2.6)   # (the layout and the window are saved once they settle)
            key("super+q")
            desk.app_process.wait(20)
            launch(size)
            check("restarted", size)
            for other in SIZES:
                resize(other)
                check("after the restart", other)
    finally:
        (out / "report.json").write_text(json.dumps({"failures": failures, "places": seen}, indent=1))
        desk.stop()
    print("\n".join(failures) or "every window size has one layout")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
