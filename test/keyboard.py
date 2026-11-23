#!/usr/bin/env python3
"""Key presses for the game through a virtual keyboard (/dev/uinput).

Keys go to whatever window has the focus, so the game window is focused
first and nothing is sent if that fails. Needs python-evdev, xdotool and
xprop, and write access to /dev/uinput. Also usable by hand:

    test/keyboard.py enter down down
"""
from __future__ import annotations

import argparse
import subprocess
import sys
import time

from evdev import UInput, ecodes


KEYS = {
    "enter": ecodes.KEY_ENTER,
    "esc": ecodes.KEY_ESC,
    "up": ecodes.KEY_UP,
    "down": ecodes.KEY_DOWN,
    "left": ecodes.KEY_LEFT,
    "right": ecodes.KEY_RIGHT,
    "shift": ecodes.KEY_LEFTSHIFT,
    "tab": ecodes.KEY_TAB,
    "space": ecodes.KEY_SPACE,
    "backspace": ecodes.KEY_BACKSPACE,
    "home": ecodes.KEY_HOME,
    "end": ecodes.KEY_END,
    "pageup": ecodes.KEY_PAGEUP,
    "pagedown": ecodes.KEY_PAGEDOWN,
}
KEYS.update({chr(c): getattr(ecodes, f"KEY_{chr(c).upper()}") for c in range(ord("a"), ord("z") + 1)})
KEYS.update({str(d): getattr(ecodes, f"KEY_{d}") for d in range(10)})


QWERTZ_LAYOUTS = ("de", "at", "ch", "cz", "sk", "hu", "si", "hr")


def qwertz() -> bool:
    """True on a keyboard layout with Y and Z swapped. The virtual keyboard
    sends key positions, the game reads letters: its "Z" (power notch up) is
    the Y position on such layouts. Override with JRETS_TEST_LAYOUT=qwerty|qwertz."""
    import os
    forced = os.environ.get("JRETS_TEST_LAYOUT", "").lower()
    if forced in ("qwerty", "qwertz"):
        return forced == "qwertz"
    text = _out(["gsettings", "get", "org.gnome.desktop.input-sources", "sources"])
    found = __import__("re").search(r"'xkb', '([a-z]+)", text)
    if not found:
        found = __import__("re").search(r"X11 Layout: ([a-z]+)", _out(["localectl", "status"]))
    return bool(found) and found.group(1) in QWERTZ_LAYOUTS


def letter(name: str) -> str:
    """The key to press so the game sees this letter."""
    if name in ("y", "z") and qwertz():
        return "z" if name == "y" else "y"
    return name


WINDOW_MARKERS = ("JREAST", "steam_app_2111630")


def _out(cmd: list[str]) -> str:
    try:
        return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=3, check=False).stdout
    except Exception:
        return ""


def game_window() -> int | None:
    root = _out(["xprop", "-root", "_NET_CLIENT_LIST"])
    if "#" not in root:
        return None
    for raw_id in root.split("#", 1)[1].replace(",", " ").split():
        props = _out(["xprop", "-id", raw_id, "_NET_WM_NAME", "WM_CLASS"])
        if any(marker in props for marker in WINDOW_MARKERS):
            return int(raw_id, 16)
    return None


def active_window() -> int | None:
    # Empty when a native Wayland window (not an Xwayland client) has focus.
    out = _out(["xdotool", "getactivewindow"]).strip()
    return int(out) if out.isdigit() else None


def ensure_game_focus(timeout: float = 10.0, win: int | None = None) -> bool:
    """uinput keys go to whatever window has focus. Make that the game, or
    report failure so the caller does not type into an unrelated application.
    Pass win to skip the (slow) window search."""
    if win is None:
        win = game_window()
    if win is None:
        print("keyboard: game window not found; not sending keys", file=sys.stderr)
        return False
    if active_window() == win:
        return True
    print(f"keyboard: game window 0x{win:x} not focused; activating it", file=sys.stderr)
    deadline = time.time() + timeout
    while time.time() < deadline:
        # mutter can ignore the _NET_ACTIVE_WINDOW request (seen during the white
        # startup phase); it does follow an explicit X input-focus change, so do both.
        for verb in ("windowactivate", "windowfocus"):
            subprocess.run(["xdotool", verb, str(win)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3, check=False)
        time.sleep(0.5)
        if active_window() == win:
            time.sleep(0.3)  # let Wine process FocusIn before the first key
            return True
    print("keyboard: could not focus the game window; not sending keys", file=sys.stderr)
    return False


class Keyboard:
    """One virtual keyboard kept open for many taps, with the game window
    remembered. Starting a new process per tap costs about 2 s each (window
    search plus device creation); this costs one xdotool call."""

    def __init__(self, hold: float = 0.08) -> None:
        self.hold = hold
        self.ui = UInput({ecodes.EV_KEY: sorted(set(KEYS.values()))}, name="jrets-linux-test-keyboard")
        self.created = time.time()
        self.win: int | None = None

    def close(self) -> None:
        self.ui.close()

    def window(self, refresh: bool = False) -> int | None:
        if self.win is None or refresh:
            self.win = game_window()
        return self.win

    def focus(self) -> bool:
        win = self.window()
        if win is not None and active_window() == win:
            return True
        # Not focused, or the remembered window is gone: look again.
        return ensure_game_focus(win=self.window(refresh=True))

    def tap(self, chords: list[tuple[int, ...]], delay: float = 0.18, focus: bool = True) -> bool:
        """Tap the chords in order. False (nothing sent) if the game cannot be focused."""
        if focus and not self.focus():
            return False
        # The compositor needs a moment to pick up a new input device.
        wait = self.created + 0.3 - time.time()
        if wait > 0:
            time.sleep(wait)
        for index, chord in enumerate(chords):
            if index:
                time.sleep(delay)
            for code in chord:
                self.ui.write(ecodes.EV_KEY, code, 1)
                self.ui.syn()
            time.sleep(self.hold)
            for code in reversed(chord):
                self.ui.write(ecodes.EV_KEY, code, 0)
                self.ui.syn()
        return True


def parse_key(name: str) -> tuple[int, ...]:
    """A key name, or a '+'-joined chord like 'shift+tab' (pressed together)."""
    codes = []
    for part in name.lower().split("+"):
        key = KEYS.get(part)
        if key is None:
            valid = ", ".join(sorted(KEYS))
            raise argparse.ArgumentTypeError(f"unknown key {part!r}; valid keys: {valid}")
        codes.append(key)
    return tuple(codes)


def main() -> int:
    parser = argparse.ArgumentParser(description="Send simple keyboard taps through /dev/uinput.")
    parser.add_argument("keys", nargs="+", type=parse_key, help="keys to tap in order")
    parser.add_argument("--hold", type=float, default=0.08, help="seconds to hold each key")
    parser.add_argument("--delay", type=float, default=0.18, help="seconds between key taps")
    parser.add_argument("--no-focus", action="store_true",
                        help="send keys to whatever is focused instead of focusing the game window first")
    args = parser.parse_args()

    keyboard = Keyboard(hold=args.hold)
    try:
        return 0 if keyboard.tap(args.keys, delay=args.delay, focus=not args.no_focus) else 3
    finally:
        keyboard.close()


if __name__ == "__main__":
    raise SystemExit(main())
