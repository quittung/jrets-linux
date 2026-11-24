#!/usr/bin/env python3
"""Live test: start the game through Steam, load a line, drive, check the mod's log.

    test/drive_test.py                 # Hachikō line, 30 s of driving
    test/drive_test.py --roll 300      # a longer drive
    test/drive_test.py --line tokaido --schedule 8 --station 17 --roll 600 --stop-every 90
                                       # Atami-Tokyo schedule from Kawasaki, stopping now and then

What it does: launches the game, waits for the start-up load, skips the intro,
opens the line list, selects the line, starts it, waits for departure time,
releases the brake and applies power, lets the train roll, closes the game.
It passes when the mod's log shows the expected route on screen, the position
advancing, no missing frames and no "problem:" line.

It types into the game with a virtual keyboard and looks at the game window,
so: leave the game window alone while it runs. It only types while the game
window has the focus. See docs/TESTING.md for what it needs.

No game artwork is shipped with this script. The first run for a line finds
it in the list by a fixed sequence of key presses, checks from the mod's log
that the right route loaded, and then saves a small picture of the line's tile
from your own game under test/local/. Later runs find the tile by that
picture, which keeps working when a game update reorders the list.
"""
from __future__ import annotations

import argparse
import datetime as dt
import os
import re
import shlex
import signal
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import common  # noqa: E402
import keyboard  # noqa: E402
import screen  # noqa: E402

# Per line: the key presses that reach its tile from where the line list opens
# (a two-column grid), and text the route's file name must contain.
LINES = {
    "hachiko": {"keys": "down*7 right", "route": "hachiko"},
    "tokaido": {"keys": "down*2", "route": "tokaido"},
}
ROW_PITCH = 117      # px between rows of the line list at 1920x1080
ROWS_VISIBLE = 4


def expand_keys(spec: str) -> list[str]:
    keys = []
    for word in spec.split():
        name, _, count = word.partition("*")
        keys += [name] * (int(count) if count else 1)
    return keys


class DriveTest:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.game = common.game_dir()
        self.started = time.time()
        self.run_dir = HERE / "runs" / dt.datetime.now().strftime("%Y%m%d-%H%M%S")
        self.run_dir.mkdir(parents=True)
        self.log_file = (self.run_dir / "drive_test.log").open("a", buffering=1)
        self.keys = keyboard.Keyboard()
        self.template_path = HERE / "local" / f"line_{args.line}.png"
        self.verbose_switch = self.game / "TrainSimMovieMF_mod.verbose"
        self.made_verbose = False

    # ---- small helpers ----------------------------------------------------

    def log(self, text: str) -> None:
        line = f"{dt.datetime.now().isoformat(timespec='milliseconds')} {text}"
        print(line, flush=True)
        self.log_file.write(line + "\n")

    def session(self) -> str:
        return common.mod_session(self.game, self.started)

    def tap(self, *names: str, gap: float = 0.25, after: float = 0.3) -> None:
        self.log("keys: " + " ".join(names))
        if not self.keys.tap([keyboard.parse_key(keyboard.letter(n)) for n in names], delay=gap):
            self.log("keys NOT sent: the game window could not be focused")
        time.sleep(after)

    def shot(self):
        for refresh in (False, True):
            window = self.keys.window(refresh=refresh)
            image = screen.capture(window) if window is not None else None
            if image is not None:
                return image
        return None

    def state(self) -> str:
        image = self.shot()
        return screen.classify(image) if image is not None else ""

    def save_shot(self, name: str) -> None:
        image = self.shot()
        if image is not None:
            image.save(self.run_dir / f"{name}.png")

    def wait_state(self, wanted: set[str], timeout: float, hold: float = 0.0) -> str | None:
        """Wait until the window shows one of the states and keeps showing it for `hold` seconds."""
        self.log(f"waiting for {'/'.join(sorted(wanted))} (up to {timeout:g} s)")
        deadline = time.time() + timeout
        held, since, seen = None, 0.0, None
        while time.time() < deadline:
            if common.game_pid() is None:
                self.log("the game is gone")
                return None
            state = self.state()
            now = time.time()
            if state != seen:
                self.log(f"screen: {state or 'no screenshot'}")
                seen = state
            if state in wanted:
                if state != held:
                    held, since = state, now
                if now - since >= hold:
                    return state
            else:
                held = None
            time.sleep(0.2)
        self.log("timed out")
        return None

    # ---- steps --------------------------------------------------------------

    def launch(self) -> bool:
        if common.game_pid() is not None:
            self.log("the game is already running; close it first")
            return False
        command = shlex.split(os.environ.get("STEAM_CMD", "steam")) + ["-applaunch", common.APPID]
        self.log("launching: " + " ".join(command))
        deadline = time.time() + self.args.launch_timeout
        next_try = 0.0
        while time.time() < deadline:
            if common.game_pid() is not None:
                break
            if time.time() >= next_try:
                # Steam ignores a launch while it is still starting up or busy
                # with an update, so ask again now and then.
                subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
                next_try = time.time() + 30
            time.sleep(1)
        else:
            self.log("the game did not start (is Steam running and the game up to date?)")
            return False
        self.log(f"game process {common.game_pid()}")
        while time.time() < deadline:
            if self.keys.window(refresh=True) is not None:
                self.log("game window is there")
                return True
            if common.game_pid() is None:
                break
            time.sleep(1)
        self.log("the game window did not appear")
        return False

    def wait_initial_load(self) -> None:
        """The mod's loading panel looks like "video" to screen.classify, and
        an Enter pressed during the load is lost, so wait for the mod's log to
        say the load is over. Falls back to the screen when it never does."""
        self.log("waiting for the mod's log to report the initial load")
        deadline = time.time() + self.args.load_timeout
        while time.time() < deadline and common.game_pid() is not None:
            if "initial load took" in self.session():
                self.log("initial load reported")
                time.sleep(0.5)
                return
            if self.state() == "menu":
                return
            time.sleep(0.2)
        self.log("initial load not reported; going by the screen alone")

    def to_line_list(self) -> bool:
        first = self.wait_state({"video", "menu"}, 15)
        if first is None:
            return False
        if first == "video":                       # the intro
            self.tap("enter", after=0.0)
            if self.wait_state({"menu"}, self.args.load_timeout, hold=1.0) is None:
                return False
        self.save_shot("1-menu")
        self.tap("enter", after=0.0)               # "Drive"
        return self.wait_state({"video"}, 20) is not None

    def line_list(self):
        """Screenshot scaled to 1920x1080 as a BGR array, and the selection
        box in it as (left, top, right, bottom), or None for either."""
        import cv2
        import numpy as np

        image = self.shot()
        if image is None:
            return None, None
        img = cv2.resize(cv2.cvtColor(np.array(image), cv2.COLOR_RGB2BGR), (1920, 1080))
        # The selection box is a saturated red frame inside the list panel.
        # Only long runs of red count: some tiles have small red swatches.
        panel = img[220:740, 90:900]
        red = (panel[:, :, 2] > 190) & (panel[:, :, 1] < 60) & (panel[:, :, 0] < 60)
        ys = np.nonzero(red.sum(axis=1) > 250)[0]
        xs = np.nonzero(red.sum(axis=0) > 70)[0]
        if not len(xs) or not len(ys):
            return img, None
        return img, (90 + int(xs.min()), 220 + int(ys.min()), 90 + int(xs.max()), 220 + int(ys.max()))

    def select_by_keys(self) -> bool:
        """First run for a line: fixed key presses. Remembers what the tile
        looks like so it can be saved once the route has proved to be right."""
        import cv2

        self.log(f"no saved tile picture for '{self.args.line}'; selecting by key presses: {self.args.line_keys}")
        time.sleep(0.5)
        self.tap(*expand_keys(self.args.line_keys))
        time.sleep(0.5)
        img, box = self.line_list()
        self.pending_template = None
        if box is None:
            self.log("no selection box found; the tile picture will not be saved")
            return True
        left, top, right, bottom = box
        # The tile looks different while selected, so step off it sideways,
        # take the picture, and step back.
        away, back = ("left", "right") if (left + right) / 2 > 500 else ("right", "left")
        self.tap(away)
        time.sleep(0.4)
        img, _ = self.line_list()
        self.tap(back)
        time.sleep(0.4)
        if img is not None and right - left > 60 and bottom - top > 40:
            inset = 10
            self.pending_template = img[top + inset:bottom - inset, left + inset:right - inset].copy()
            cv2.imwrite(str(self.run_dir / "2-tile-candidate.png"), self.pending_template)
        return True

    def select_by_picture(self) -> bool:
        """Steer the selection box onto the tile that matches the saved picture."""
        import cv2

        template = cv2.imread(str(self.template_path))
        if template is None:
            self.log(f"cannot read {self.template_path}")
            return False
        th, tw = template.shape[:2]
        last = None
        for step in range(40):
            time.sleep(0.4)                        # the list scrolls with an animation
            img, box = self.line_list()
            if box is None:
                self.log("no selection box visible (not on the line list?)")
                return False
            cx, cy = (box[0] + box[2]) / 2, (box[1] + box[3]) / 2
            _, score, _, where = cv2.minMaxLoc(cv2.matchTemplate(img, template, cv2.TM_CCOEFF_NORMED))
            if score < 0.8:
                if last is not None and abs(last[0] - cx) < 150 and abs(last[1] - cy) < 50:
                    # The tile changes its look once selected; trust where it
                    # was seen one move ago.
                    self.log("selection box is on the tile")
                    return True
                # Not on screen: one screenful down. The list scrolls with the
                # box, so every row passes through view.
                self.log(f"tile not visible (best match {score:.2f}); one screenful down")
                self.tap(*["down"] * ROWS_VISIBLE)
                continue
            tx, ty = where[0] + tw / 2, where[1] + th / 2
            last = (tx, ty)
            dx, dy = tx - cx, ty - cy
            if abs(dy) < 50 and abs(dx) < 150:
                self.log("selection box is on the tile")
                return True
            moves = []
            if abs(dy) >= 50:
                moves += ["down" if dy > 0 else "up"] * max(1, round(abs(dy) / ROW_PITCH))
            if abs(dx) >= 150:
                moves += ["right" if dx > 0 else "left"]
            self.tap(*moves)
        self.log("could not reach the tile")
        return False

    def start_route(self) -> bool:
        self.save_shot("2-line-list")
        self.pending_template = None
        ok = self.select_by_picture() if self.template_path.exists() else self.select_by_keys()
        if not ok:
            return False
        self.save_shot("3-line-selected")
        self.tap("enter", after=1.0)               # to the settings screen; the box is on START
        if not self.choose_schedule_and_station():
            return False
        self.tap("enter", after=0.0)               # START
        self.log(f"waiting for the route video (up to {self.args.route_timeout:g} s)")
        deadline = time.time() + self.args.route_timeout
        while time.time() < deadline:
            text = self.session()
            if "route video on screen" in text:
                break
            if "problem: route" in text:
                self.log("the mod reports the route could not be opened")
                return False
            if common.game_pid() is None:
                self.log("the game is gone")
                return False
            time.sleep(0.2)
        else:
            self.log("no route video")
            return False
        routes = re.findall(r"  route (\S+): \d+x\d+", self.session())
        route = routes[-1] if routes else ""
        self.log(f"route on screen: {route}")
        if self.args.route_match not in route:
            self.log(f"that is not the expected line (no '{self.args.route_match}' in the name). "
                     f"Pass other --line-keys, or delete {self.template_path} if it is out of date.")
            return False
        if self.pending_template is not None:
            import cv2
            self.template_path.parent.mkdir(exist_ok=True)
            cv2.imwrite(str(self.template_path), self.pending_template)
            self.log(f"saved the tile picture for later runs: {self.template_path}")
        return True

    def step(self, spec: str, after: float = 1.0) -> None:
        """Key presses on the settings screens; the lists animate, so wait after each."""
        self.tap(*expand_keys(spec), gap=0.25, after=after)

    def choose_schedule_and_station(self) -> bool:
        """On the settings screen (box on START): pick the schedule by its
        place in the list and the departure station by its place along the
        line. Without either option the line's first schedule from its first
        station is driven, as before."""
        a = self.args
        if a.schedule:
            self.log(f"schedule: number {a.schedule} in the list (0 = first)")
            self.step("up up enter")               # START -> departure -> schedule; open the list
            self.step(f"down*{a.schedule}")
            self.save_shot("3a-schedule")
            self.step("enter")                     # back on the settings screen, box on START
        if a.station:
            self.log(f"departure station: {a.station} steps along the line from the schedule's first")
            self.step("up enter")                  # START -> departure; open the station list
            self.step(f"right*{a.station}")
            self.save_shot("3b-station")
            self.step("enter")
        if a.schedule or a.station:
            self.save_shot("3c-settings")
        return True

    def stop_and_go(self) -> None:
        """Brake to a stand, wait, and start again: the slow running, creeping
        and standing of a station stop, which a plain roll never produces."""
        self.log("braking to a stop")
        for _ in range(8):
            self.tap("q", after=0.2)
        time.sleep(self.args.stop_hold)
        self.log("starting again")
        self.tap("m")
        for _ in range(self.args.notches):
            self.tap("z", after=0.3)

    def drive(self) -> bool:
        self.log(f"waiting {self.args.departure_wait:g} s for departure time")
        time.sleep(self.args.departure_wait)
        if common.game_pid() is None:
            self.log("the game is gone")
            return False
        self.tap("m")                               # release the brake
        for _ in range(self.args.notches):
            self.tap("z", after=0.3)                # power notch up
        self.log(f"rolling for {self.args.roll:g} s")
        end = time.time() + self.args.roll
        next_stop = time.time() + self.args.stop_every if self.args.stop_every else None
        halfway = False
        while time.time() < end:
            if common.game_pid() is None:
                self.log("the game is gone")
                return False
            if not halfway and end - time.time() < self.args.roll / 2:
                self.save_shot("4-driving")
                halfway = True
            if next_stop is not None and time.time() >= next_stop:
                self.stop_and_go()
                next_stop = time.time() + self.args.stop_every
            time.sleep(0.5)
        return True

    def quit_game(self) -> None:
        pid = common.game_pid()
        if pid is None:
            return
        self.log("closing the game")
        # Leave the mod time to write its last 10-second status line.
        os.kill(pid, signal.SIGTERM)
        deadline = time.time() + 10
        while time.time() < deadline and common.game_pid() is not None:
            time.sleep(0.5)
        pid = common.game_pid()
        if pid is not None:
            os.kill(pid, signal.SIGKILL)

    def verdict(self) -> bool:
        text = self.session()
        (self.run_dir / "mod-session.log").write_text(text)
        problems = [line.strip() for line in text.splitlines() if "problem:" in line]
        status = [line for line in text.splitlines() if "route so far:" in line or "route closed:" in line]
        ok = True
        if not status:
            self.log("FAIL: the mod's log has no route status line")
            return False
        last = status[-1]
        missing = re.search(r"(\d+) missing frames", last)
        frames = [int(n) for n in re.findall(r"at frame (\d+)", text)]
        draws = re.search(r"(\d+) draws", last)
        self.log("mod log: " + last.strip())
        if missing is None or int(missing.group(1)) != 0:
            self.log("FAIL: missing frames")
            ok = False
        if len(frames) >= 2 and frames[-1] - frames[0] < self.args.min_advance:
            self.log(f"FAIL: the position advanced by {frames[-1] - frames[0]} frames, expected at least {self.args.min_advance}")
            ok = False
        elif len(frames) < 2 and (draws is None or int(draws.group(1)) < 600):
            self.log("FAIL: too little driving recorded to judge")
            ok = False
        for line in problems:
            self.log("FAIL: " + line)
            ok = False
        return ok

    def run(self) -> int:
        if not common.mod_installed(self.game):
            self.log(f"the mod is not installed in {self.game}; run ./install.sh install out/TrainSimMovieMF.dll")
            return 2
        self.log(f"game folder: {self.game}")
        self.log(f"run folder: {self.run_dir}")
        if self.args.verbose and not self.verbose_switch.exists():
            self.verbose_switch.touch()
            self.made_verbose = True
            self.log("verbose mod log switched on for this run")
        ok = False
        try:
            if self.launch():
                self.wait_initial_load()
                ok = self.to_line_list() and self.start_route() and self.drive()
        finally:
            if not self.args.keep_open:
                self.quit_game()
            self.keys.close()
            if self.made_verbose:
                self.verbose_switch.unlink(missing_ok=True)
        if ok:
            ok = self.verdict()
        else:
            (self.run_dir / "mod-session.log").write_text(self.session())
            self.log("FAIL: the drive did not complete")
        self.log("PASS" if ok else "FAIL")
        return 0 if ok else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--line", default="hachiko", help="name for the line; known: " + ", ".join(LINES))
    parser.add_argument("--line-keys", help='key presses from the top of the line list, e.g. "down*7 right"')
    parser.add_argument("--route-match", help="text the route's file name must contain")
    parser.add_argument("--schedule", type=int, default=0,
                        help="place of the schedule in the line's schedule list, 0 = first (default)")
    parser.add_argument("--station", type=int, default=0,
                        help="departure station: steps along the line from the schedule's first station (default 0)")
    parser.add_argument("--stop-every", type=float, default=0.0,
                        help="while rolling, brake to a stop and start again every this many seconds (default: never)")
    parser.add_argument("--stop-hold", type=float, default=8.0, help="seconds to stand at each stop (default 8)")
    parser.add_argument("--verbose", action="store_true",
                        help="switch on the mod's verbose log for this run (a status line every 2 s)")
    parser.add_argument("--roll", type=float, default=30.0, help="seconds to let the train roll (default 30)")
    parser.add_argument("--departure-wait", type=float, default=35.0,
                        help="seconds between route start and releasing the brake (default 35)")
    parser.add_argument("--notches", type=int, default=5, help="power notches to apply (default 5)")
    parser.add_argument("--min-advance", type=int, default=60, help="frames the position must advance (default 60)")
    parser.add_argument("--launch-timeout", type=float, default=180.0)
    parser.add_argument("--load-timeout", type=float, default=400.0)
    parser.add_argument("--route-timeout", type=float, default=300.0)
    parser.add_argument("--keep-open", action="store_true", help="do not close the game at the end")
    args = parser.parse_args()
    known = LINES.get(args.line, {})
    args.line_keys = args.line_keys or known.get("keys")
    args.route_match = args.route_match or known.get("route")
    if not args.line_keys or not args.route_match:
        parser.error(f"line '{args.line}' is not known: give --line-keys and --route-match")
    return DriveTest(args).run()


if __name__ == "__main__":
    raise SystemExit(main())
