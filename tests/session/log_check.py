#!/usr/bin/env python3
"""What went wrong in ForeverTAS session logs, as a person using the app would have felt it.

    log_check.py [--json] [--stop-ms 1000] LOG...

Each problem is one line: its kind, how many times, the worst one, when it first happened, and an
example. Kinds: crash, freeze (the window did not respond), lost GPU device, failure (a step that
failed: search, view, saving...), Qt warning, slow stop (Stop to the search's end), flood (the log
dropped lines), unclosed (the session ended without closing). Exit status 1 when there is any.
"""

import argparse
import json
import re
import statistics
import subprocess
import sys
from collections import OrderedDict
from pathlib import Path

ENTRY = re.compile(r"^(\d\d):(\d\d):(\d\d)\.(\d{3}) \[(\d+)\] (.*)$")

# Stack frames that say nothing about what the window was busy with.
GENERIC_FRAME = re.compile(
    r"^(libc\.so|libm\.so|libstdc\+\+|libglib|libgcc|ld-linux|pthread_|__libc|__cxa|_start|operator new|"
    r"QWaitCondition|QEventLoop|QEventDispatcher|QCoreApplication|QApplication|QGuiApplication|"
    r"QObject::event|QThread|QTimerInfoList|g_main_|std::chrono|QPlatformAccessibility::setRootObject)"
)

FAILURES = [
    # (kind, pattern); first match wins
    ("lost GPU device", re.compile(r"device was lost|GPU stopped responding|left the device unusable")),
    ("failure", re.compile(
        r"(^search \d+ failed|^viewer failed|^run preview: (a frame failed|the map could not be loaded)|"
        r"^in-game view: a frame failed|^in-game: .*(cannot present|could not be made)|"
        r"^GPU module .*could not be (installed|loaded)|^settings: saving .* failed|cannot be saved in|"
        r"^replay inputs failed|^open .* failed|^remote: a group machine failed|^remote: cannot listen|"
        r"^mcp: .*failed|^mcp: cannot listen|^terminate|^lending: could not|^gamepad: SDL could not start|"
        r"produced no viewable frames)")),
    ("refused", re.compile(r"^gpu calibration: \d+ candidates refused|^run code refused")),
]


class Symbols:
    """Names for code addresses (module+0xOFFSET) of binaries found in some folders (unstripped development builds; the
    debug files kept for a release), with addr2line."""

    def __init__(self, folders):
        self.files = {}
        for folder in folders:
            for path in Path(folder).rglob("*"):
                if path.is_file() and (path.suffix in ("", ".so") or ".so." in path.name):
                    self.files.setdefault(path.name, str(path))

    def rename(self, texts):
        frames = {}
        for text in texts:
            for module, offset in re.findall(r"([\w.+-]+)\+0x([0-9a-f]+)", text):
                if module in self.files:
                    frames.setdefault(module, set()).add(offset)
        names = {}
        for module, offsets in frames.items():
            offsets = sorted(offsets)
            result = subprocess.run(["addr2line", "-f", "-C", "-e", self.files[module]] + ["0x" + o for o in offsets],
                                    capture_output=True, text=True)
            lines = result.stdout.splitlines()
            for index, offset in enumerate(offsets):
                name = lines[2 * index] if 2 * index < len(lines) else "??"
                if name != "??":
                    names[f"{module}+0x{offset}"] = f"{ShortName(name)} ({module})"
        pattern = re.compile("|".join(re.escape(frame) for frame in sorted(names, key=len, reverse=True)))
        return [pattern.sub(lambda match: names[match.group(0)], text) if names else text for text in texts]


def ShortName(name):
    """AppPreferences::readComputeBackends from a whole C++ signature."""
    name = re.sub(r"\(.*$", "", name)
    while re.search(r"<[^<>]*>", name):
        name = re.sub(r"<[^<>]*>", "", name)
    name = name.split(" ")[-1]
    return "::".join(name.split("::")[-2:])


def Signature(stack_text):
    """The most specific frame most samples of a stall were in."""
    match = re.search(r"(\d+) samples; innermost:.*?; a stack:\n(.*?); in:\n(.*)", stack_text, re.S)
    if not match:
        return "?"
    samples = int(match.group(1))
    stack = [line.strip() for line in match.group(2).splitlines() if line.strip()]
    inclusive = {}
    for line in match.group(3).splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) == 2 and parts[0].isdigit():
            inclusive[parts[1]] = int(parts[0])
    for frame in stack:
        if GENERIC_FRAME.match(frame) or "+0x" in frame and frame.startswith(("libc.", "libQt6Core")):
            continue
        if inclusive.get(frame, 0) >= 0.6 * samples:
            return frame
    for frame in stack:
        if not GENERIC_FRAME.match(frame):
            return frame
    return stack[0] if stack else "?"


def Place(frame):
    """A frame as a place: functions by name, unnamed code by its library (offsets differ build to build)."""
    match = re.match(r"^([^ +]+)\+0x[0-9a-f]+$", frame)
    return match.group(1) if match else frame


OUR_FRAME = re.compile(r"^(.*) \((ForeverTAS|AppRun\.wrapped|libforevertas[\w.-]*|forevertas[\w.-]*)\)$")


def Ours(stack_text):
    """The innermost frame of the typical stack that is the app's own code, named (when symbols were given); not
    the freeze watch's own sampling, which every sample goes through."""
    match = re.search(r"; a stack:\n(.*?); in:", stack_text, re.S)
    for frame in (match.group(1).splitlines() if match else []):
        found = OUR_FRAME.match(frame.strip())
        if found and "OnSample" not in found.group(1):
            return found.group(1)
    return None


def StallKind(body):
    window = re.search(r"window thread: (.*?)(?=\n  render thread: |\Z)", body, re.S)
    render = re.search(r"render thread: (.*)", body, re.S)
    window_text = window.group(1) if window else ""
    waiting = re.search(r"innermost: (libc\.so\.6\+0x[0-9a-f]+|pthread_cond_wait)", window_text) and \
        "QWaitCondition::wait" in window_text.split("; in:")[0]
    stack = render.group(1) if waiting and render else window_text
    place = Place(Signature(stack))
    ours = Ours(stack)
    if ours and ours not in place:
        place += ", from " + ours
    return ("window waited for drawing, in " if waiting and render else "window busy, in ") + place


class Problems:
    def __init__(self):
        self.items = OrderedDict()

    def add(self, kind, key, time, value=None, example=None, span=None):
        item = self.items.setdefault((kind, key), {"kind": kind, "what": key, "count": 0, "first": time,
                                                   "values": [], "example": example, "spans": []})
        item["count"] += 1
        if value is not None:
            item["values"].append(value)
        if span is not None:
            item["spans"].append(span)   # (start, end) in ms of the day, with value


def Clock(match):
    h, m, s, ms = (int(match.group(i)) for i in range(1, 5))
    return ((h * 60 + m) * 60 + s) * 1000 + ms


def Check(path, stop_budget_ms, still_running=False, symbols=None):
    with open(path, encoding="utf-8", errors="replace") as file:
        header, items = CheckLines(file, stop_budget_ms, still_running, symbols)
    header["log"] = path
    return header, items


def CheckLines(lines, stop_budget_ms=1000, still_running=False, symbols=None):
    """The problems in a log's lines (a whole log, or the part written during one step)."""
    entries = []  # [time_ms, clock_text, message, continuation]
    crash = None
    closed = False
    for line in lines:
        line = line.rstrip("\n")
        match = ENTRY.match(line)
        if match:
            entries.append([Clock(match), line[:12], match.group(6), []])
        elif line.startswith("=== CRASH"):
            crash = line
        elif line.startswith("=== ForeverTAS closed normally"):
            closed = True
        elif entries:
            entries[-1][3].append(line)
    if symbols:
        stalls = [index for index, entry in enumerate(entries) if entry[2].startswith("ui stall:")]
        renamed = symbols.rename(["\n".join(entries[index][3]) for index in stalls])
        for index, text in zip(stalls, renamed):
            entries[index][3] = text.split("\n")
    # times go past midnight in long sessions
    day = 0
    for index in range(1, len(entries)):
        if entries[index][0] + day < entries[index - 1][0] - 3600_000:
            day += 86400_000
        entries[index][0] += day

    problems = Problems()
    header = {}
    pending_stop = None
    # a part of a log (a session's move) starts with the window already drawing
    drawing = not any(entry[2].startswith("ForeverTAS ") for entry in entries)
    for time, clock, message, rest in entries:
        body = "\n".join([message] + rest)
        if message.startswith("ForeverTAS ") and "log" in message:
            header["version"] = message.split()[1].rstrip(",")
        elif message.startswith("qt ") and "platform" in message:
            header["platform"] = message.split("platform ")[-1]
        elif message.startswith("gpu card") or message.startswith("GPU module"):
            header.setdefault("gpu", message)
        if message.startswith("window: graphics") and drawing is not True:
            drawing = time   # the window has drawn: freezes that start from here on are felt as such
        if message.startswith("ui stall: the window has not responded for"):
            ms = int(re.search(r"for (\d+) ms", message).group(1))
            problems.add("hang", "the window stopped responding (every thread's stack is in the log)", clock, ms,
                         span=(time - ms, time, ms))
        if message.startswith("ui stall: the window did not respond for"):
            ms = int(re.search(r"for (\d+) ms", message).group(1))
            felt = drawing is True or (drawing is not False and time - ms >= drawing)
            problems.add("freeze" if felt else "slow start", StallKind(body), clock, ms, span=(time - ms, time, ms))
        elif re.match(r"qt (warning|critical|fatal):", message):
            what = re.sub(r"^qt \w+: ", "", message)
            what = re.sub(r"0x[0-9a-f]+", "0x…", what)
            problems.add("Qt warning", what[:160], clock)
        elif re.match(r"\(\d+ lines left out: too many at once\)", message):
            problems.add("flood", "the log dropped lines (something logs in a loop)", clock,
                         int(message[1:].split()[0]))
        elif message.startswith("the previous session did not close normally"):
            pass  # about another log
        else:
            for kind, pattern in FAILURES:
                if pattern.search(message):
                    what = re.sub(r"\d+(\.\d+)?", "N", message)
                    problems.add(kind, what[:160], clock, example=message[:300])
                    break
        if message == "search: stop requested":
            pending_stop = (time, clock)
        elif pending_stop and re.match(r"search \d+ finished", message):
            took = time - pending_stop[0]
            if took > stop_budget_ms:
                problems.add("slow stop", f"Stop to the search's end over {stop_budget_ms} ms", pending_stop[1], took)
            pending_stop = None
    if crash:
        problems.add("crash", crash.strip("= "), entries[-1][1] if entries else "?")
    elif not closed and not still_running:
        problems.add("unclosed", "the session ended without closing (killed, hung, or lost power)",
                     entries[-1][1] if entries else "?")
    if entries:
        header["duration_min"] = round((entries[-1][0] - entries[0][0]) / 60000, 1)
    return header, list(problems.items.values())


def Describe(item):
    values = item["values"]
    text = f'{item["kind"]:<16}{item["count"]:>6}  {item["what"]}'
    if values and item["kind"] in ("freeze", "slow start"):
        text += f'  ({sum(values) / 1000:.1f} s in all, worst {max(values)} ms)'
    elif values and item["kind"] == "slow stop":
        text += f'  (median {int(statistics.median(values))} ms, worst {max(values)} ms)'
    return text + f'  [first {item["first"]}]'


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("logs", nargs="+")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--running", action="store_true", help="the app is still open (no closing line yet)")
    parser.add_argument("--symbols", action="append", help="a folder of the binaries that wrote the log (with symbols)")
    parser.add_argument("--places", type=int, default=6, help="freeze places listed per log")
    parser.add_argument("--stop-ms", type=int, default=1000, help="longest acceptable Stop (ms)")
    args = parser.parse_args()
    found = False
    report = []
    order = ["crash", "hang", "unclosed", "lost GPU device", "failure", "slow stop", "freeze", "slow start", "flood", "Qt warning",
             "refused"]
    for path in args.logs:
        header, items = Check(path, args.stop_ms, args.running, Symbols(args.symbols) if args.symbols else None)
        items.sort(key=lambda item: (order.index(item["kind"]), -sum(item["values"])
                                     if item["kind"] in ("freeze", "slow start") else -item["count"]))
        found = found or bool(items)
        report.append({"header": header, "problems": items})
        if not args.json:
            print(f'{path}: {header.get("version", "?")}, {header.get("platform", "?")}, '
                  f'{header.get("duration_min", 0)} min, {len(items)} problem kind(s)')
            freezes = [item for item in items if item["kind"] == "freeze"]
            if freezes:
                values = [value for item in freezes for value in item["values"]]
                print(f'  {"freezes":<16}{len(values):>6}  {sum(values) / 1000:.1f} s frozen in all, '
                      f'median {int(statistics.median(values))} ms, worst {max(values)} ms; the most time:')
            for index, item in enumerate(items):
                rank = sum(1 for other in items[:index + 1] if other["kind"] == "freeze")
                if item["kind"] != "freeze" or rank <= args.places:
                    print("  " + Describe(item))
                elif rank == args.places + 1:
                    print(f'  {"freeze":<16}{"":>6}  ... {len(freezes) - args.places} other place(s)')
    if args.json:
        json.dump(report, sys.stdout, indent=1)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
