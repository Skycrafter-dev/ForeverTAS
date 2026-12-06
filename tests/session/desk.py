"""A desktop with ForeverTAS on it, used like a person uses one: a real mouse and keyboard (the compositor's virtual
devices, so input takes the same way as a user's), what the screen shows (the compositor's own capture), and the
app's session log. The app also answers where its items are (hidden MCP tool ui_items, FOREVERTAS_AUTOMATION=1),
so a step can say "click Stop" instead of coordinates; that is for finding things only, every action goes through
the desktop.

Linux: sway, headless (an output of any size and scale, drawn on the GPU when there is one).
"""

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np


class DeskError(RuntimeError):
    pass


class App:
    """The app's MCP socket (a named pipe on Windows): ui_items and the state tools."""

    def __init__(self, path):
        self.path = path
        self.sock = None
        self.pipe = None
        self.buffer = b""
        self.next_id = 1

    def connect(self, timeout=30):
        deadline = time.monotonic() + timeout
        while True:
            try:
                if os.name == "nt":
                    self.pipe = open(self.path, "r+b", buffering=0)
                else:
                    self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    self.sock.connect(self.path)
                break
            except OSError:
                if self.sock:
                    self.sock.close()
                if time.monotonic() > deadline:
                    raise DeskError(f"the app's MCP socket {self.path} did not open")
                time.sleep(0.2)
        self.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                    "clientInfo": {"name": "desk", "version": "1"}})

    def request(self, method, params, timeout=60):
        ident = self.next_id
        self.next_id += 1
        data = json.dumps({"jsonrpc": "2.0", "id": ident, "method": method, "params": params}).encode() + b"\n"
        if self.pipe:
            self.pipe.write(data)
        else:
            self.sock.sendall(data)
            self.sock.settimeout(timeout)
        while True:
            while b"\n" not in self.buffer:
                chunk = self.pipe.read(1 << 16) if self.pipe else self.sock.recv(1 << 20)
                if not chunk:
                    raise DeskError("the app closed its MCP socket")
                self.buffer += chunk
            line, self.buffer = self.buffer.split(b"\n", 1)
            message = json.loads(line)
            if message.get("id") == ident:
                if "error" in message:
                    raise DeskError(f'{method}: {message["error"]}')
                return message["result"]

    def tool(self, name, arguments=None, timeout=60):
        result = self.request("tools/call", {"name": name, "arguments": arguments or {}}, timeout)
        payload = result.get("structuredContent")
        if payload is None:
            text = "".join(part.get("text", "") for part in result.get("content", []))
            payload = json.loads(text) if text.startswith("{") else {"text": text}
        if result.get("isError"):
            raise DeskError(f"{name}: {payload}")
        return payload

    def close(self):
        for handle in (self.sock, self.pipe):
            if handle:
                handle.close()


class Desk:
    """What every desktop shares: finding things on the app's screen by what a person reads."""

    scale = 1.0  # physical pixels per logical pixel of the window

    def items(self, **query):
        answer = self.app.tool("ui_items", query)
        self.scale = answer["window"]["scale"]
        return answer["items"]

    def find(self, text=None, timeout=10, reachable=True, **query):
        """The item showing TEXT (or matching name/type), waiting for it to appear."""
        if text is not None:
            query["text"] = text
        deadline = time.monotonic() + timeout
        while True:
            items = [item for item in self.items(**query) if item["enabled"] and (item["reaches"] or not reachable)]
            if items:
                return items[0]
            if time.monotonic() > deadline:
                raise DeskError(f"nothing on screen matches {query}")
            time.sleep(0.2)

    def click_on(self, text=None, button="left", **query):
        item = self.find(text, **query)
        self.click(item["x"] + item["width"] / 2, item["y"] + item["height"] / 2, button)
        return item

    def drag(self, x0, y0, x1, y1, steps=12, ms=300, button="left"):
        self.move(x0, y0)
        self.press(button, True)
        for step in range(1, steps + 1):
            time.sleep(ms / 1000 / steps)
            self.move(x0 + (x1 - x0) * step / steps, y0 + (y1 - y0) * step / steps)
        self.press(button, False)

    def click(self, x, y, button="left", hold_ms=40):
        self.move(x, y)
        time.sleep(0.03)
        self.press(button, True)
        time.sleep(hold_ms / 1000)
        self.press(button, False)


class SwayDesk(Desk):
    def __init__(self, work, width=1920, height=1080, scale=1.0, helpers=None):
        self.work = Path(work)
        self.width, self.height, self.output_scale = (width + 3) // 4 * 4, height, scale
        self.helpers = Path(helpers or Path(__file__).resolve().parent / "bin")
        self.runtime = Path(tempfile.mkdtemp(prefix="desk-", dir="/tmp"))
        os.chmod(self.runtime, 0o700)
        self.sway = self.input = self.app_process = None
        self.app = None
        self.env = dict(os.environ, XDG_RUNTIME_DIR=str(self.runtime))
        for name in ("WAYLAND_DISPLAY", "DISPLAY", "SWAYSOCK"):
            self.env.pop(name, None)

    # ---- the desktop
    def start(self):
        config = self.runtime / "sway.conf"
        config.write_text(
            "default_border none\ndefault_floating_border none\nfocus_follows_mouse no\n"
            f"output HEADLESS-1 resolution {self.width}x{self.height} scale {self.output_scale}\n"
            "seat * hide_cursor 0\n")
        env = dict(self.env, WLR_BACKENDS="headless", WLR_LIBINPUT_NO_DEVICES="1")
        if os.path.exists("/dev/dri/renderD128"):
            env["WLR_RENDER_DRM_DEVICE"] = "/dev/dri/renderD128"
        self.sway = subprocess.Popen(["sway", "-c", str(config)], env=env, stdout=subprocess.DEVNULL,
                                     stderr=open(self.work / "sway.log", "w"))
        deadline = time.monotonic() + 10
        while not list(self.runtime.glob("wayland-*")) or not list(self.runtime.glob("sway-ipc.*")):
            if self.sway.poll() is not None or time.monotonic() > deadline:
                raise DeskError("sway did not start (see sway.log)")
            time.sleep(0.05)
        self.env["WAYLAND_DISPLAY"] = next(p.name for p in self.runtime.glob("wayland-*") if not p.name.endswith(".lock"))
        self.env["SWAYSOCK"] = str(next(self.runtime.glob("sway-ipc.*")))
        # (the config's output line is too early for a headless output: set once it is there; a width that is a
        # multiple of 4: the screen capture fails on others, so a 1366 laptop is 1368 here)
        for _ in range(50):
            if "HEADLESS-1" in self.swaymsg("-t", "get_outputs"):
                break
            time.sleep(0.1)
        self.swaymsg("output", "HEADLESS-1", "mode", f"{self.width}x{self.height}", "scale", str(self.output_scale))
        # a session bus with the desktop portal, for the file dialogs (GTK's, as on a GNOME or sway desktop)
        portal_config = self.runtime / "config/xdg-desktop-portal"
        portal_config.mkdir(parents=True)
        (portal_config / "portals.conf").write_text("[preferred]\ndefault=gtk\n")
        bus_env = dict(self.env, XDG_CONFIG_HOME=str(self.runtime / "config"), XDG_CURRENT_DESKTOP="sway",
                       GDK_BACKEND="wayland")
        self.bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], env=bus_env,
                                    stdout=subprocess.PIPE, stderr=open(self.work / "bus.log", "w"), text=True)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.bus.stdout.readline().strip()
        self.env["XDG_CURRENT_DESKTOP"] = "sway"
        logical = (round(self.width / self.output_scale), round(self.height / self.output_scale))
        self.input = subprocess.Popen([str(self.helpers / "desk_input"), str(logical[0]), str(logical[1])],
                                      env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.logical = logical

    def stop(self):
        if self.app:
            self.app.close()
        for process in (self.app_process, self.input, getattr(self, "bus", None), self.sway):
            if process and process.poll() is None:
                process.terminate()
                try:
                    process.wait(10)
                except subprocess.TimeoutExpired:
                    process.kill()
        shutil.rmtree(self.runtime, ignore_errors=True)

    # ---- the app
    def fresh_profile(self, home, settings):
        """A first start's profile in HOME: only SETTINGS {group/key: value} (the app's settings file)."""
        shutil.rmtree(home, ignore_errors=True)
        config = Path(home) / ".config/ForeverTAS"
        config.mkdir(parents=True)
        groups = {}
        for key, value in settings.items():
            group, name = key.rsplit("/", 1)
            groups.setdefault(group, []).append(f"{name}={value}")
        (config / "ForeverTAS.conf").write_text("".join(f"[{group}]\n" + "\n".join(lines) + "\n"
                                                        for group, lines in groups.items()))

    def launch(self, command, home, extra_env=None):
        """Starts the app with HOME (its settings, logs) and waits until it answers."""
        home = Path(home)
        socket_path = str(self.runtime / "mcp.sock")
        env = dict(self.env, HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
                   QT_QPA_PLATFORM="wayland", FOREVERTAS_AUTOMATION="1", FOREVERTAS_MCP_SOCKET=socket_path,
                   **(extra_env or {}))
        self.started = time.monotonic()
        self.app_process = subprocess.Popen(list(command) + ["--enable-mcp"], env=env,
                                            stdout=open(self.work / "app.out", "a"), stderr=subprocess.STDOUT,
                                            start_new_session=True)
        self.home = home
        self.app = App(socket_path)
        self.app.connect()
        self.wait_window()

    def close_app(self, timeout=20):
        """Closes the window as a person does (the compositor's close), and waits for the app to end."""
        self.swaymsg("[app_id=\".*\"] kill")
        try:
            self.app_process.wait(timeout)
        except subprocess.TimeoutExpired:
            os.killpg(self.app_process.pid, signal.SIGABRT)
            raise DeskError(f"the app did not close within {timeout} s")

    def log_path(self):
        logs = sorted((self.home / ".local/share/ForeverTAS/ForeverTAS/logs").glob("ForeverTAS-*.log"))
        return logs[-1] if logs else None

    def swaymsg(self, *args):
        return subprocess.run(["swaymsg", *args], env=self.env, capture_output=True, text=True).stdout

    def window(self):
        """The app's window on the output (logical pixels)."""
        tree = json.loads(self.swaymsg("-t", "get_tree", "-r"))
        found = []

        def walk(node):
            if node.get("pid") == self.app_process.pid and node.get("rect"):
                found.append(node)
            for child in node.get("nodes", []) + node.get("floating_nodes", []):
                walk(child)
        walk(tree)
        return found[0]["rect"] if found else None

    def windows(self):
        """Every window on the desktop: (app_id or class, title, rect, pid, floating). A dialog that belongs to a
        window floats over it (sway tiles windows that belong to none)."""
        tree = json.loads(self.swaymsg("-t", "get_tree", "-r"))
        found = []

        def walk(node, floating):
            if node.get("pid"):
                found.append((node.get("app_id") or (node.get("window_properties") or {}).get("class"),
                              node.get("name"), node.get("rect"), node.get("pid"), floating))
            for child in node.get("nodes", []):
                walk(child, floating)
            for child in node.get("floating_nodes", []):
                walk(child, True)
        walk(tree, False)
        return found

    def choose_file(self, path, timeout=10):
        """In the file dialog that is open (the portal's): types PATH and accepts it, as a person does. Returns
        whether the dialog came over the app's window (attached to it) rather than as a window of its own."""
        deadline = time.monotonic() + timeout
        while not any(window[0] == "xdg-desktop-portal-gtk" for window in self.windows()):
            if time.monotonic() > deadline:
                raise DeskError("no file dialog opened")
            time.sleep(0.1)
        time.sleep(0.4)
        attached = any(window[0] == "xdg-desktop-portal-gtk" and window[4] for window in self.windows())
        self.key("ctrl+l")
        time.sleep(0.2)
        self.type(str(path))
        time.sleep(0.2)
        self.key("Return")
        while any(window[0] == "xdg-desktop-portal-gtk" for window in self.windows()):
            if time.monotonic() > deadline:
                raise DeskError("the file dialog did not close")
            time.sleep(0.1)
        return attached

    def wait_window(self, timeout=30):
        deadline = time.monotonic() + timeout
        while self.window() is None:
            if self.app_process.poll() is not None:
                raise DeskError(f"the app ended ({self.app_process.returncode}) before showing its window")
            if time.monotonic() > deadline:
                raise DeskError("the window did not appear")
            time.sleep(0.1)

    # ---- input
    def send(self, command):
        self.input.stdin.write(command + "\n")
        self.input.stdin.flush()
        answer = self.input.stdout.readline().strip()
        if answer != "ok":
            raise DeskError(f"input: {answer or 'the input helper ended'}")

    def to_screen(self, x, y):
        rect = self.window()
        return round(rect["x"] + x), round(rect["y"] + y)

    def move(self, x, y):
        sx, sy = self.to_screen(x, y)
        self.send(f"move {sx} {sy}")

    def press(self, button, down):
        self.send(f"{'down' if down else 'up'} {button}")

    def wheel(self, x, y, steps):
        self.move(x, y)
        self.send(f"wheel {steps}")

    def key(self, combo):
        self.send(f"key {combo}")

    def hold(self, name, down):
        """A key held down (True) or let go, as a driver holds the throttle."""
        self.send(f"{'keydown' if down else 'keyup'} {name}")

    def type(self, text):
        self.send(f"type {text}")

    # ---- what the screen shows
    def screenshot(self, path=None):
        """The output as an RGB array (physical pixels); also saved to PATH (PNG) when given."""
        data = subprocess.run(["grim", "-t", "ppm", "-"], env=self.env, capture_output=True, check=True).stdout
        header, rest = data.split(b"\n", 1)
        size, rest = rest.split(b"\n", 1)
        width, height = map(int, size.split())
        _, pixels = rest.split(b"\n", 1)
        image = np.frombuffer(pixels, dtype=np.uint8).reshape(height, width, 3)
        if path:
            subprocess.run(["grim", "-t", "png", str(path)], env=self.env, check=True)
        return image

    def window_image(self, image=None):
        """The window's part of the screen (physical pixels)."""
        image = self.screenshot() if image is None else image
        rect = self.window()
        s = self.output_scale
        return image[round(rect["y"] * s):round((rect["y"] + rect["height"]) * s),
                     round(rect["x"] * s):round((rect["x"] + rect["width"]) * s)]


class XDesk(Desk):
    """An X11 desktop: Xvfb (no GPU: drawn by Mesa on the CPU, as in a VM) with openbox, xdotool's XTest input, the
    portal's file dialogs. --x-server can name another server command (Xorg on a GPU)."""

    def __init__(self, work, width=1920, height=1080, display=":57", server=None):
        self.work = Path(work)
        self.width, self.height, self.display = width, height, display
        self.server_command = server
        self.output_scale = 1.0
        self.runtime = Path(tempfile.mkdtemp(prefix="xdesk-", dir="/tmp"))
        os.chmod(self.runtime, 0o700)
        self.app = self.app_process = self.server = self.wm = self.bus = None
        self.env = dict(os.environ, XDG_RUNTIME_DIR=str(self.runtime), DISPLAY=display)
        for name in ("WAYLAND_DISPLAY", "SWAYSOCK"):
            self.env.pop(name, None)

    def start(self):
        command = (self.server_command.split() if self.server_command else
                   ["Xvfb", self.display, "-screen", "0", f"{self.width}x{self.height}x24", "-nolisten", "tcp"])
        self.server = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=open(self.work / "x.log", "w"))
        deadline = time.monotonic() + 10
        while subprocess.run(["xdpyinfo"], env=self.env, capture_output=True).returncode != 0:
            if self.server.poll() is not None or time.monotonic() > deadline:
                raise DeskError("the X server did not start (see x.log)")
            time.sleep(0.1)
        self.wm = subprocess.Popen(["openbox"], env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        portal_config = self.runtime / "config/xdg-desktop-portal"
        portal_config.mkdir(parents=True)
        (portal_config / "portals.conf").write_text("[preferred]\ndefault=gtk\n")
        bus_env = dict(self.env, XDG_CONFIG_HOME=str(self.runtime / "config"), XDG_CURRENT_DESKTOP="openbox",
                       GDK_BACKEND="x11")
        self.bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], env=bus_env,
                                    stdout=subprocess.PIPE, stderr=open(self.work / "bus.log", "w"), text=True)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.bus.stdout.readline().strip()
        self.env["XDG_CURRENT_DESKTOP"] = "openbox"

    def stop(self):
        if self.app:
            self.app.close()
        for process in (self.app_process, self.wm, self.bus, self.server):
            if process and process.poll() is None:
                process.terminate()
                try:
                    process.wait(10)
                except subprocess.TimeoutExpired:
                    process.kill()
        shutil.rmtree(self.runtime, ignore_errors=True)

    fresh_profile = SwayDesk.fresh_profile
    log_path = SwayDesk.log_path

    def launch(self, command, home, extra_env=None):
        home = Path(home)
        socket_path = str(self.runtime / "mcp.sock")
        env = dict(self.env, HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
                   QT_QPA_PLATFORM="xcb", FOREVERTAS_AUTOMATION="1", FOREVERTAS_MCP_SOCKET=socket_path,
                   **(extra_env or {}))
        self.app_process = subprocess.Popen(list(command) + ["--enable-mcp"], env=env,
                                            stdout=open(self.work / "app.out", "a"), stderr=subprocess.STDOUT,
                                            start_new_session=True)
        self.home = home
        self.app = App(socket_path)
        self.app.connect()
        deadline = time.monotonic() + 30
        while self.window_id() is None:
            if self.app_process.poll() is not None or time.monotonic() > deadline:
                raise DeskError("the window did not appear")
            time.sleep(0.1)
        # maximized, as most people use it
        self.xdotool("windowsize", self.window_id(), str(self.width), str(self.height))
        self.xdotool("windowmove", self.window_id(), "0", "0")
        time.sleep(0.5)

    def xdotool(self, *args):
        return subprocess.run(["xdotool", *args], env=self.env, capture_output=True, text=True).stdout.strip()

    def windows_of(self, pid, name=None):
        args = ["search", "--onlyvisible", "--pid", str(pid)] + (["--name", name] if name else [])
        return [line for line in self.xdotool(*args).splitlines() if line]

    def window_id(self):
        windows = self.windows_of(self.app_process.pid)
        best = None
        for window in windows:
            geometry = self.geometry(window)
            if best is None or geometry["width"] * geometry["height"] > best[1]:
                best = (window, geometry["width"] * geometry["height"])
        return best[0] if best else None

    def geometry(self, window):
        values = dict(line.split("=", 1) for line in
                      self.xdotool("getwindowgeometry", "--shell", window).splitlines() if "=" in line)
        return {"x": int(values.get("X", 0)), "y": int(values.get("Y", 0)),
                "width": int(values.get("WIDTH", 0)), "height": int(values.get("HEIGHT", 0))}

    def window(self):
        window = self.window_id()
        return self.geometry(window) if window else None

    def close_app(self, timeout=20):
        self.xdotool("windowclose", self.window_id())
        try:
            self.app_process.wait(timeout)
        except subprocess.TimeoutExpired:
            os.killpg(self.app_process.pid, signal.SIGABRT)
            raise DeskError(f"the app did not close within {timeout} s")

    # ---- input
    def move(self, x, y):
        rect = self.window()
        self.xdotool("mousemove", str(round(rect["x"] + x * self.scale)), str(round(rect["y"] + y * self.scale)))

    def press(self, button, down):
        self.xdotool("mousedown" if down else "mouseup", {"left": "1", "middle": "2", "right": "3"}[button])

    def wheel(self, x, y, steps):
        self.move(x, y)
        for _ in range(abs(steps)):
            self.xdotool("click", "5" if steps > 0 else "4")

    def key(self, combo):
        self.xdotool("key", "--clearmodifiers", combo)

    def hold(self, name, down):
        self.xdotool("keydown" if down else "keyup", name)

    def type(self, text):
        self.xdotool("type", "--delay", "8", text)

    # ---- the screen
    def screenshot(self, path=None):
        data = subprocess.run("xwd -root -silent | convert xwd:- ppm:-", shell=True, env=self.env,
                              capture_output=True, check=True).stdout
        _, rest = data.split(b"\n", 1)
        size, rest = rest.split(b"\n", 1)
        width, height = map(int, size.split())
        _, pixels = rest.split(b"\n", 1)
        image = np.frombuffer(pixels, dtype=np.uint8).reshape(height, width, 3)
        if path:
            subprocess.run(f"xwd -root -silent | convert xwd:- '{path}'", shell=True, env=self.env, check=True)
        return image

    def window_image(self, image=None):
        image = self.screenshot() if image is None else image
        rect = self.window()
        return image[rect["y"]:rect["y"] + rect["height"], rect["x"]:rect["x"] + rect["width"]]

    # ---- file dialogs
    def choose_file(self, path, timeout=10):
        """In the portal's file dialog: types PATH and accepts it. Returns whether the dialog is transient for the
        app's window (shown over it)."""
        deadline = time.monotonic() + timeout
        dialogs = []
        while not dialogs:
            dialogs = [window for window in self.xdotool("search", "--onlyvisible", "--class",
                                                         "xdg-desktop-portal-gtk").splitlines() if window]
            if time.monotonic() > deadline:
                raise DeskError("no file dialog opened")
            time.sleep(0.1)
        time.sleep(0.4)
        transient = subprocess.run(["xprop", "-id", dialogs[0], "WM_TRANSIENT_FOR"], env=self.env,
                                   capture_output=True, text=True).stdout
        attached = "window id" in transient
        self.xdotool("windowactivate", "--sync", dialogs[0])
        self.key("ctrl+l")
        time.sleep(0.2)
        self.type(str(path))
        time.sleep(0.2)
        self.key("Return")
        while self.xdotool("search", "--onlyvisible", "--class", "xdg-desktop-portal-gtk"):
            if time.monotonic() > deadline:
                raise DeskError("the file dialog did not close")
            time.sleep(0.1)
        return attached


class KWinDesk(Desk):
    """KDE's desktop: KWin, headless (--virtual; on the GPU with --drm), its fake input (desk_input), screenshots
    from KWin itself (ScreenShot2), the portal's file dialogs. KWin tells no window's place: the app's window is
    maximized, and found by where the app sees the pointer when the desk puts it somewhere."""

    def __init__(self, work, width=1920, height=1080, scale=1.0, helpers=None, drm=False):
        self.work = Path(work)
        self.width, self.height, self.output_scale = width, height, scale
        self.helpers = Path(helpers or Path(__file__).resolve().parent / "bin")
        self.drm = drm
        self.runtime = Path(tempfile.mkdtemp(prefix="kdesk-", dir="/tmp"))
        os.chmod(self.runtime, 0o700)
        self.kwin = self.input = self.app_process = self.bus = None
        self.app = None
        self.offset = None
        self.env = dict(os.environ, XDG_RUNTIME_DIR=str(self.runtime))
        for name in ("WAYLAND_DISPLAY", "DISPLAY", "SWAYSOCK"):
            self.env.pop(name, None)

    fresh_profile = SwayDesk.fresh_profile
    log_path = SwayDesk.log_path

    def start(self):
        portal_config = self.runtime / "config/xdg-desktop-portal"
        portal_config.mkdir(parents=True)
        (portal_config / "portals.conf").write_text("[preferred]\ndefault=gtk\n")
        self.socket = "ftdesk-kwin"
        bus_env = dict(self.env, XDG_CONFIG_HOME=str(self.runtime / "config"), XDG_CURRENT_DESKTOP="KDE",
                       WAYLAND_DISPLAY=self.socket, GDK_BACKEND="wayland")
        self.bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], env=bus_env,
                                    stdout=subprocess.PIPE, stderr=open(self.work / "bus.log", "w"), text=True)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.bus.stdout.readline().strip()
        self.env["XDG_CURRENT_DESKTOP"] = "KDE"
        # KWin of its own settings: the screenshot plugin on (what the desk sees), no animations; and the desk's
        # Python allowed to take screenshots (KWin asks the caller's desktop entry)
        (self.runtime / "config/kwinrc").write_text("[Plugins]\nscreenshotEnabled=true\n"
                                                    "[KDE]\nAnimationDurationFactor=0\n")
        applications = self.runtime / "data/applications"
        applications.mkdir(parents=True)
        (applications / "ftdesk.desktop").write_text(
            "[Desktop Entry]\nType=Application\nName=ForeverTAS session test\n"
            f"Exec={os.path.realpath(sys.executable)}\nNoDisplay=true\n"
            "X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2\n")
        command = ["kwin_wayland", "--virtual", "--no-lockscreen", "--socket", self.socket,
                   "--width", str(self.width), "--height", str(self.height), "--scale", str(self.output_scale)]
        if self.drm:
            command.append("--drm")
        data_dirs = os.environ.get("XDG_DATA_DIRS", "/usr/local/share:/usr/share")
        self.kwin = subprocess.Popen(command, env=dict(self.env, KWIN_WAYLAND_NO_PERMISSION_CHECKS="1",
                                                       KWIN_SCREENSHOT_NO_PERMISSION_CHECKS="1",
                                                       XDG_CONFIG_HOME=str(self.runtime / "config"),
                                                       XDG_DATA_DIRS=f"{self.runtime / 'data'}:{data_dirs}"),
                                     stdout=subprocess.DEVNULL, stderr=open(self.work / "kwin.log", "w"))
        deadline = time.monotonic() + 15
        while not (self.runtime / self.socket).exists():
            if self.kwin.poll() is not None or time.monotonic() > deadline:
                raise DeskError("KWin did not start (see kwin.log)")
            time.sleep(0.05)
        self.env["WAYLAND_DISPLAY"] = self.socket
        logical = (round(self.width / self.output_scale), round(self.height / self.output_scale))
        self.input = subprocess.Popen([str(self.helpers / "desk_input"), str(logical[0]), str(logical[1])],
                                      env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.logical = logical

    def stop(self):
        if self.app:
            self.app.close()
        for process in (self.app_process, self.input, self.kwin, self.bus):
            if process and process.poll() is None:
                process.terminate()
                try:
                    process.wait(10)
                except subprocess.TimeoutExpired:
                    process.kill()
        shutil.rmtree(self.runtime, ignore_errors=True)

    def launch(self, command, home, extra_env=None):
        home = Path(home)
        socket_path = str(self.runtime / "mcp.sock")
        env = dict(self.env, HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
                   QT_QPA_PLATFORM="wayland", FOREVERTAS_AUTOMATION="1", FOREVERTAS_MCP_SOCKET=socket_path,
                   **(extra_env or {}))
        self.app_process = subprocess.Popen(list(command) + ["--enable-mcp"], env=env,
                                            stdout=open(self.work / "app.out", "a"), stderr=subprocess.STDOUT,
                                            start_new_session=True)
        self.home = home
        self.app = App(socket_path)
        self.app.connect()
        time.sleep(1.5)
        self.key("super+Prior")   # KWin's Maximize, as most people use the window
        time.sleep(0.8)
        self.calibrate()

    def calibrate(self):
        """The window's place on the screen, from where the app sees the pointer."""
        self.offset = None
        for x, y in ((self.logical[0] // 2, self.logical[1] // 2), (self.logical[0] // 3, self.logical[1] // 3)):
            self.send(f"move {x} {y}")
            self.send(f"rel 1 1")
            time.sleep(0.3)
            seen = self.app.tool("ui_items", {"limit": 1})["window"].get("pointer")
            if seen:
                self.offset = (x + 1 - seen["x"], y + 1 - seen["y"])
                return
        raise DeskError("the app never saw the pointer: where is its window?")

    def close_app(self, timeout=20):
        self.key("alt+F4")
        try:
            self.app_process.wait(timeout)
        except subprocess.TimeoutExpired:
            os.killpg(self.app_process.pid, signal.SIGABRT)
            raise DeskError(f"the app did not close within {timeout} s")

    def window(self):
        width = self.app.tool("ui_items", {"limit": 1})["window"]
        return {"x": self.offset[0], "y": self.offset[1], "width": width["width"], "height": width["height"]}

    send = SwayDesk.send

    def move(self, x, y):
        self.send(f"move {round(self.offset[0] + x)} {round(self.offset[1] + y)}")

    press = SwayDesk.press
    wheel = SwayDesk.wheel
    key = SwayDesk.key
    hold = SwayDesk.hold
    type = SwayDesk.type

    def screenshot(self, path=None):
        """What KWin shows (its ScreenShot2 interface), as an RGB array."""
        import dbus  # noqa: PLC0415 (only this desktop needs it)
        bus = dbus.bus.BusConnection(self.env["DBUS_SESSION_BUS_ADDRESS"])
        shot = bus.get_object("org.kde.KWin", "/org/kde/KWin/ScreenShot2")
        read, write = os.pipe()
        meta = shot.CaptureWorkspace({"native-resolution": True}, dbus.types.UnixFd(write),
                                     dbus_interface="org.kde.KWin.ScreenShot2")
        os.close(write)
        data = b""
        while True:
            chunk = os.read(read, 1 << 20)
            if not chunk:
                break
            data += chunk
        os.close(read)
        width, height, stride = int(meta["width"]), int(meta["height"]), int(meta["stride"])
        pixels = np.frombuffer(data, dtype=np.uint8)[:stride * height].reshape(height, stride)[:, :width * 4]
        image = pixels.reshape(height, width, 4)[:, :, [2, 1, 0]]   # (QImage ARGB32: B G R A in memory)
        if path:
            from PIL import Image  # noqa: PLC0415
            Image.fromarray(np.ascontiguousarray(image)).save(path)
        return image

    def window_image(self, image=None):
        image = self.screenshot() if image is None else image
        rect = self.window()
        s = self.output_scale
        return image[round(rect["y"] * s):round((rect["y"] + rect["height"]) * s),
                     round(rect["x"] * s):round((rect["x"] + rect["width"]) * s)]

    def choose_file(self, path, timeout=10):
        """In the portal's file dialog (its own window: KWin focuses it): types PATH and accepts it. Whether it
        belongs to the app's window is not told here."""
        time.sleep(1.5)
        self.key("ctrl+l")
        time.sleep(0.2)
        self.type(str(path))
        time.sleep(0.2)
        self.key("Return")
        time.sleep(1.0)
        return True
