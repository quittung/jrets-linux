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
after a jump). Then it creeps forwards with a slip back now and then, and
stands with the position flickering between two frames, as a train does at a
platform; standing must miss no frame and cause at most 2 seeks. Last, it plays on a disk made to pause for 1 s about every 4 s: forwards, at double speed and in reverse, at most 9 draws each may miss a frame (the same without reading ahead is printed for comparison). About 2 min. It finds a Proton's Wine and the game by itself;
`WINE`, `GAME_DIR` and `MOVIE` override. Output goes to `test/runs/offline/`.

## Live drive test

```bash
test/drive_test.py              # Hachikō line, 30 s of driving, about 2.5 min in all
test/drive_test.py --roll 300   # a longer drive
# Tōkaidō line, the Atami–Tokyo schedule 1560E (number 8 in the list) from
# Shinagawa (18 stations along), braking to a stop every 90 s, verbose log
test/drive_test.py --line tokaido --route-match atami_tokyo --schedule 8 --station 18 \
    --roll 600 --stop-every 90 --verbose
```

`--schedule` and `--station` count key presses on the game's settings
screen: the schedule's place in the line's list (0 = first) and the departure
station's place along the line from the schedule's first. They depend on
which lines you own and on the game version; check the screenshots
`3a-schedule.png` and `3b-station.png` in the run folder.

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
| Long drives | by hand, Tōkaidō line Tokyo–Atami and back, 19 + 41 min, Proton Experimental, 2026-11-23 | Tokyo–Atami: 0 missing frames in 65,533 draws. Atami–Tokyo: one short stutter near the end, 46 missing frames in 141,577 draws and 5,790 seeks (normally a handful) |
| Atami–Tokyo after the cache fix | 2026-11-24, offline test, and two automated drives of schedule 1560E (from Kawasaki with the old build, from Shinagawa with the new), 10 min each, braking to a stop every 60 or 90 s | Offline: the file has keyframes 59 frames apart against 30 elsewhere; creeping with slips went from 6 missed draws and 43 seeks to 2 and 0, standing with a flickering position from 17 seeks to 0. Both drives: 0 missing frames, 2 seeks. Neither drive reached the last kilometres before Tokyo (the second was stopped by the train's safety system 3.3 km before Shimbashi), so the stutter was not reproduced live and its exact cause is not confirmed |
| Other play | by hand, 2026-11-22: all owned lines, a second route in one session, station changes, reversing, 50 % overspeed | worked, except choppy video in reverse; the cause was addressed afterwards and checked offline (4 of 300 frames late at the turn-around, 299 before), not yet re-checked by hand |
| Shinagawa–Tokyo with a reverse, on the DLL GitHub built | by hand, Atami–Tokyo schedule from Shinagawa to Tokyo, 10.5 min, Proton Experimental, verbose log, 2026-12-03 | fine by eye throughout. Reversing about 450 frames soon after departure: 0 missing frames, 8 seeks. Whole drive: 10 seeks (5,790 before the cache fix), 13 missing frames in 36,608 draws, all within one 2 s stretch 45 s before the end, longest run 4 draws (about 70 ms), where the game was asking for about 350 video frames per second, six times the recorded rate |
| Disk busy with a Steam download | by hand, Keihin-Tōhoku line, Proton Experimental, 2026-12-04 and -05 | v1.0.0: stutter in a few places, 439 missing frames in 71,684 draws; the log (with the stall report added that evening) showed single reads of the route file taking 0.9 to 1.2 s. With reading ahead: one drive of 11 min, 0 missing frames in 38,588 draws, slowest disk read 262 ms, longest wait for file data 17 ms; no read as slow as the evening before occurred, so a second-long pause being absorbed is shown in the offline test only |
| The v1.0.1 release archive | automated, Hachikō line, 30 s of driving, Proton Experimental, 2026-12-05, installed with its own `./install.sh` | 0 missing frames in 3,491 draws, longest wait for file data 1 ms, slowest disk read 79 ms |
| Proton 9.0 | one start, 2026-11-23 | the game hangs at start-up; unsupported |
| Intel integrated graphics (laptop, 16 GB) | by hand, 2026-11-23 | mod works; the game needs extra swap and runs at about 28 frames/s, too slow to play |

Not covered: Steam Deck; graphics cards other than the one desktop and the
one laptop; a driver that really refuses the NV12 texture format (the
fallback was only run forced); plain Wine without Proton; the intro by eye on
Valve's Proton builds (the automated runs skip it).
