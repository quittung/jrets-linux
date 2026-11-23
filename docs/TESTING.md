# Testing

Two tests. Both need your own installed copy of the game; neither ships
anything of the game's.

## Offline test

```bash
test/offline_test.sh
```

Runs the programs in `src/tests/` under Wine, without starting the game: it
reads one route file through the game's DLL, checks that an MP4 header comes
out, forces a crash inside the game's DLL and checks it is survived, decodes
frames after far jumps, and plays 600 frames forwards and 300 backwards at the
game's pace (up to 9 late frames each are accepted: both runs start right
after a jump). About 30 s. It finds a Proton's Wine and the game by itself;
`WINE`, `GAME_DIR` and `MOVIE` override. Output goes to `test/runs/offline/`.

## Live drive test

```bash
test/drive_test.py              # Hachikō line, 30 s of driving, about 2.5 min in all
test/drive_test.py --roll 300   # a longer drive
```

Starts the game through Steam, waits for the start-up load, skips the intro,
opens the line list, selects the line, starts it, waits for departure time,
releases the brake, applies power, lets the train roll and closes the game.
It passes when the mod's log shows the expected route on screen, the position
advancing, zero missing frames and no `problem:` line. Each run leaves a
folder under `test/runs/` with its log, the mod's log for the session and a
few screenshots.

What it needs:

- The mod installed, Steam running, the game set to the Proton you want to
  test (Steam: game properties, Compatibility).
- Python 3 with `python-evdev`, `numpy`, `Pillow`, `opencv` and
  `python-xlib`; the tools `xdotool` and `xprop`.
- Write access to `/dev/uinput` for the virtual keyboard (on most desktops:
  membership of the `input` group, or a udev rule).
- An X11 or Xwayland game window. Developed on GNOME under Wayland; other
  desktops are untested.

While it runs, leave the game window alone. It types only when the game
window has the focus, and re-focuses it when needed, so anything you type
then lands in the game.

**Keyboard layout.** The virtual keyboard sends key positions and the game
reads letters. On QWERTZ layouts Y and Z are swapped; the test detects that
from the desktop settings. `JRETS_TEST_LAYOUT=qwerty` or `qwertz` overrides.

**Finding the line without artwork.** No picture from the game is in this
repository. The first run for a line reaches its tile by a fixed sequence of
key presses, confirms from the mod's log that the right route loaded, and
then saves a picture of the tile from your own game in `test/local/`. Later
runs steer the selection box onto the tile by that picture, which keeps
working when a game update reorders the list. If the fixed sequence is out of
date, pass your own, e.g.
`--line-keys "down*7 right" --route-match hachiko`. For another line:
`--line tokaido --line-keys "…" --route-match tokaido`.

## What was covered before the first release

All on game build 26725264, November 2026.

| What | How | Result |
|---|---|---|
| Valve Proton 10.0-4b, Proton Hotfix (Wine 11.0), Proton Experimental (11.0), GE-Proton11-12 | one automated Hachikō drive each, 2026-11-23 | route video on screen, 0 missing frames in about 3,500 draws each |
| GE-Proton10-30 | development build, many automated drives | same |
| A longer drive | by hand, Tōkaidō line, 10 min, Proton Experimental, 2026-11-23 | 0 missing frames in 36,348 draws, fine by eye |
| Long drives | by hand, Tōkaidō line Tokyo–Atami and back, 19 + 41 min, Proton Experimental, 2026-11-23 | Tokyo–Atami: 0 missing frames in 65,533 draws. Atami–Tokyo: one short stutter near the end, 46 missing frames in 141,577 draws; this file has twice the keyframe interval of the others tested, and the decoder's cache is too small for it (not yet fixed) |
| Other play | by hand, 2026-11-22: all owned lines, a second route in one session, station changes, reversing, 50 % overspeed | worked, except choppy video in reverse; the cause was addressed afterwards and checked offline (4 of 300 frames late at the turn-around, 299 before), not yet re-checked by hand |
| Proton 9.0 | one start, 2026-11-23 | the game hangs at start-up; unsupported |
| Intel integrated graphics (laptop, 16 GB) | by hand, 2026-11-23 | mod works; the game needs extra swap and runs at about 28 frames/s, too slow to play |

Not covered: Steam Deck; graphics cards other than the one desktop and the
one laptop; a driver that really refuses the NV12 texture format (the
fallback was only run forced); plain Wine without Proton; the intro by eye on
Valve's Proton builds (the automated runs skip it).
