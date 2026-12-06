"""The desktop on Windows: the session a person is logged into (this script must run there, not in a service).
Input is SendInput's (the same way as a mouse and keyboard), the screen is captured with GDI, file dialogs are the
real ones (the app's IFileDialog). The app keeps its settings in the registry and its logs in the user's local
app data, as for a user: start() clears both for a fresh profile.
"""

import ctypes
import os
import shutil
import subprocess
import time
import winreg
from ctypes import wintypes
from pathlib import Path

import numpy as np
from PIL import ImageGrab

from desk import App, Desk, DeskError

user32 = ctypes.WinDLL("user32", use_last_error=True)
ctypes.windll.shcore.SetProcessDpiAwareness(2)  # physical pixels everywhere

INPUT_MOUSE, INPUT_KEYBOARD = 0, 1
MOUSEEVENTF_MOVE, MOUSEEVENTF_ABSOLUTE, MOUSEEVENTF_VIRTUALDESK = 0x0001, 0x8000, 0x4000
MOUSEEVENTF_WHEEL, MOUSEEVENTF_HWHEEL = 0x0800, 0x1000
BUTTONS = {"left": (0x0002, 0x0004), "right": (0x0008, 0x0010), "middle": (0x0020, 0x0040)}
KEYEVENTF_KEYUP, KEYEVENTF_UNICODE, KEYEVENTF_EXTENDEDKEY = 0x0002, 0x0004, 0x0001
WM_CLOSE = 0x0010
GW_OWNER = 4

KEYS = {"ctrl": 0x11, "control": 0x11, "shift": 0x10, "alt": 0x12, "super": 0x5B, "meta": 0x5B,
        "return": 0x0D, "enter": 0x0D, "escape": 0x1B, "esc": 0x1B, "tab": 0x09, "space": 0x20,
        "backspace": 0x08, "delete": 0x2E, "insert": 0x2D, "home": 0x24, "end": 0x23, "page_up": 0x21,
        "page_down": 0x22, "left": 0x25, "up": 0x26, "right": 0x27, "down": 0x28}
EXTENDED = {0x2E, 0x2D, 0x24, 0x23, 0x21, 0x22, 0x25, 0x26, 0x27, 0x28}


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("mouseData", wintypes.DWORD),
                ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class INPUTUNION(ctypes.Union):
    _fields_ = [("mi", MOUSEINPUT), ("ki", KEYBDINPUT), ("padding", ctypes.c_byte * 32)]


class INPUT(ctypes.Structure):
    _fields_ = [("type", wintypes.DWORD), ("u", INPUTUNION)]


def Send(*inputs):
    array = (INPUT * len(inputs))(*inputs)
    if user32.SendInput(len(inputs), array, ctypes.sizeof(INPUT)) != len(inputs):
        raise DeskError(f"SendInput failed ({ctypes.get_last_error()}): is the desktop locked?")


def Mouse(flags, dx=0, dy=0, data=0):
    return INPUT(INPUT_MOUSE, INPUTUNION(mi=MOUSEINPUT(dx, dy, data, flags, 0, 0)))


def Key(vk=0, up=False, unicode=None):
    if unicode is not None:
        return INPUT(INPUT_KEYBOARD, INPUTUNION(ki=KEYBDINPUT(0, unicode, KEYEVENTF_UNICODE | (KEYEVENTF_KEYUP if up
                                                                                              else 0), 0, 0)))
    flags = (KEYEVENTF_KEYUP if up else 0) | (KEYEVENTF_EXTENDEDKEY if vk in EXTENDED else 0)
    return INPUT(INPUT_KEYBOARD, INPUTUNION(ki=KEYBDINPUT(vk, 0, flags, 0, 0)))


def VirtualKey(name):
    lowered = name.lower()
    if lowered in KEYS:
        return KEYS[lowered]
    if len(name) == 1 and name.isalnum():
        return ord(name.upper())
    if lowered.startswith("f") and lowered[1:].isdigit():
        return 0x6F + int(lowered[1:])
    raise DeskError(f"no key {name}")


def TopWindows(pid):
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True
    user32.EnumWindows(each, 0)
    return found


def ClassName(hwnd):
    buffer = ctypes.create_unicode_buffer(256)
    user32.GetClassNameW(hwnd, buffer, 256)
    return buffer.value


class WinDesk(Desk):
    def __init__(self, work):
        self.work = Path(work)
        self.app = self.app_process = None
        self.local = Path(os.environ["LOCALAPPDATA"]) / "ForeverTAS/ForeverTAS"

    def start(self):
        pass

    def stop(self):
        if self.app:
            self.app.close()
        if self.app_process and self.app_process.poll() is None:
            self.app_process.kill()

    def fresh_profile(self, home, settings):
        """A first start's profile: no settings (the registry key), no TASes, tabs nor logs (the app's data
        folders), then SETTINGS {group/key: value}."""
        subprocess.run(["reg", "delete", r"HKCU\Software\ForeverTAS\ForeverTAS", "/f"], capture_output=True)
        for folder in (Path(os.environ["LOCALAPPDATA"]) / "ForeverTAS", Path(os.environ["APPDATA"]) / "ForeverTAS"):
            shutil.rmtree(folder, ignore_errors=True)
        for key, value in settings.items():
            group, name = key.rsplit("/", 1)
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, rf"Software\ForeverTAS\ForeverTAS\{group}") as handle:
                winreg.SetValueEx(handle, name, 0, winreg.REG_SZ, value)

    def launch(self, command, home=None, extra_env=None):
        pipe = f"ftdesk-{os.getpid()}"
        env = dict(os.environ, FOREVERTAS_AUTOMATION="1", FOREVERTAS_MCP_SOCKET=pipe, **(extra_env or {}))
        self.launched = time.time()
        self.app_process = subprocess.Popen(list(command) + ["--enable-mcp"], env=env,
                                            stdout=open(self.work / "app.out", "a"), stderr=subprocess.STDOUT)
        self.app = App(rf"\\.\pipe\{pipe}")
        self.app.connect()
        deadline = time.monotonic() + 30
        while self.hwnd() is None:
            if self.app_process.poll() is not None or time.monotonic() > deadline:
                raise DeskError("the window did not appear")
            time.sleep(0.1)
        user32.SetForegroundWindow(self.hwnd())

    def hwnd(self):
        windows = [hwnd for hwnd in TopWindows(self.app_process.pid) if ClassName(hwnd) != "#32770"]
        if not windows:
            return None
        rect = wintypes.RECT()

        def area(hwnd):
            user32.GetClientRect(hwnd, ctypes.byref(rect))
            return rect.right * rect.bottom
        return max(windows, key=area)

    def close_app(self, timeout=20):
        user32.PostMessageW(self.hwnd(), WM_CLOSE, 0, 0)
        try:
            self.app_process.wait(timeout)
        except subprocess.TimeoutExpired:
            self.app_process.kill()
            raise DeskError(f"the app did not close within {timeout} s")

    def log_path(self):
        logs = [log for log in (self.local / "logs").glob("ForeverTAS-*.log")
                if log.stat().st_mtime >= self.launched - 5]
        return max(logs, key=lambda log: log.stat().st_mtime) if logs else None

    def window(self):
        """The window's client area on the screen (physical pixels)."""
        hwnd = self.hwnd()
        if hwnd is None:
            return None
        rect, origin = wintypes.RECT(), wintypes.POINT(0, 0)
        user32.GetClientRect(hwnd, ctypes.byref(rect))
        user32.ClientToScreen(hwnd, ctypes.byref(origin))
        return {"x": origin.x, "y": origin.y, "width": rect.right, "height": rect.bottom}

    def visible_window_height(self):
        """How much of the window (logical pixels from its top) is above the taskbar: the screen's work area."""
        area = wintypes.RECT()
        user32.SystemParametersInfoW(0x0030, 0, ctypes.byref(area), 0)   # SPI_GETWORKAREA
        rect = self.window()
        return (area.bottom - rect["y"]) / self.scale

    # ---- input
    def to_screen(self, x, y):
        rect = self.window()
        return round(rect["x"] + x * self.scale), round(rect["y"] + y * self.scale)

    def move(self, x, y):
        sx, sy = self.to_screen(x, y)
        left, top = user32.GetSystemMetrics(76), user32.GetSystemMetrics(77)
        width, height = user32.GetSystemMetrics(78), user32.GetSystemMetrics(79)
        Send(Mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK,
                   round((sx - left) * 65535 / (width - 1)), round((sy - top) * 65535 / (height - 1))))

    def press(self, button, down):
        Send(Mouse(BUTTONS[button][0 if down else 1]))

    def wheel(self, x, y, steps):
        self.move(x, y)
        Send(Mouse(MOUSEEVENTF_WHEEL, data=ctypes.c_uint32(-120 * steps).value))

    def key(self, combo):
        keys = [VirtualKey(name) for name in combo.split("+")]
        Send(*[Key(vk) for vk in keys], *[Key(vk, up=True) for vk in reversed(keys)])

    def hold(self, name, down):
        Send(Key(VirtualKey(name), up=not down))

    def type(self, text):
        for character in text:
            Send(Key(unicode=ord(character)), Key(unicode=ord(character), up=True))
            time.sleep(0.008)

    # ---- the screen
    def screenshot(self, path=None):
        image = ImageGrab.grab(all_screens=True)
        if path:
            image.save(path)
        return np.asarray(image.convert("RGB"))

    def window_image(self, image=None):
        image = self.screenshot() if image is None else image
        left, top = user32.GetSystemMetrics(76), user32.GetSystemMetrics(77)
        rect = self.window()
        x, y = rect["x"] - left, rect["y"] - top
        return image[y:y + rect["height"], x:x + rect["width"]]

    # ---- file dialogs
    def choose_file(self, path, timeout=10):
        """In the app's open dialog: types PATH in the file name box and accepts it. Returns whether the dialog
        belongs to the app's window (shown over it, the window disabled meanwhile)."""
        deadline = time.monotonic() + timeout
        while True:
            dialogs = [hwnd for hwnd in TopWindows(self.app_process.pid) if ClassName(hwnd) == "#32770"]
            if dialogs:
                break
            if time.monotonic() > deadline:
                raise DeskError("no file dialog opened")
            time.sleep(0.1)
        dialog = dialogs[0]
        attached = user32.GetWindow(dialog, GW_OWNER) == self.hwnd()
        time.sleep(0.5)
        user32.SetForegroundWindow(dialog)
        self.key("alt+n")
        time.sleep(0.2)
        self.key("ctrl+a")
        self.type(str(Path(path)))
        time.sleep(0.2)
        self.key("Return")
        while any(ClassName(hwnd) == "#32770" for hwnd in TopWindows(self.app_process.pid)):
            if time.monotonic() > deadline:
                raise DeskError("the file dialog did not close")
            time.sleep(0.1)
        return attached
