# jrets-linux

An unofficial mod that makes **JR EAST Train Simulator** (Steam) playable on
Linux under Proton.

On stock Proton the game starts with a white screen for about two and a half
minutes, the intro flickers, and the route video, which is the whole view out
of the cab, is missing, loops or stutters. With this mod:

| | Stock Proton | With the mod |
|---|---|---|
| Start-up | white screen, about 2.5 min | about 30 s, with a loading bar |
| Intro | flickers against the menu | plays normally |
| Route video | missing, looping or stuttering | plays correctly |

It is one file, a replacement for the game's video DLL, put in place by a
small install script. Nothing is installed outside the game folder, and Proton
itself is not changed.

## Disclaimer

This project is not affiliated with, endorsed by or supported by East Japan
Railway Company, Ongakukan or anyone else involved in the game. Do not ask
them for help with a modded game.

**No keys, no game code, no artwork.** Everything in this repository and in
the release archives is our own work, plus an open-source video decoder
(FFmpeg, see [THIRD_PARTY.md](THIRD_PARTY.md)). The route videos stay
encrypted on your disk; the mod reads them through the game's own DLL, which
stays in your game folder, and never sees or stores the key. To use the mod
you need your own copy of the game.

## What you need

- JR EAST Train Simulator installed through Steam on Linux.
- **Proton 10 or newer**, Valve's or GE-Proton. Proton 9 and older do not run
  the game at all, with or without the mod.
- A PC that runs the game on Windows. The mod does not make the game lighter:
  it needs about 10 GB of memory and a capable graphics card, as it does on
  Windows.

## Install

1. Download the latest `jrets-linux-<version>.zip` from the
   [Releases page](https://github.com/quittung/jrets-linux/releases) and
   unpack it anywhere.
2. Close the game.
3. In the unpacked folder, run:

   ```bash
   ./install.sh install
   ```

The script finds the game through Steam's library list, keeps the game's own
DLL beside the mod as `TrainSimMovieMF_orig.dll` (the mod needs it there), and
puts the mod's DLL in its place. It looks before it changes anything and
refuses when something is not as expected. If it cannot find the game: in
Steam, right-click the game, Manage, Browse local files, and run

```bash
GAME_DIR="<that folder>" ./install.sh install
```

No launch options are needed. `./install.sh status` shows what is installed.

### After a game update

A game update, or Steam's "Verify integrity of game files", puts the game's
own DLL back, and the game is as broken as before. Run `./install.sh install`
again. The mod finds what it needs in the game's DLL by its contents, not by
version, so small updates should keep working; if an update changes too much,
routes will not load and the mod's log says why.

### Uninstall

```bash
./install.sh uninstall
```

puts the game's DLL back and removes every file the mod created.

## If something is wrong

The mod writes `TrainSimMovieMF_mod.log` in the game folder: one short block
per session, the last five kept. Lines starting with `problem:` say what went
wrong. The log contains no personal paths and can be pasted into a bug report
as it is; please include it.

- **A route does not load** and a window says the route video could not be
  loaded: the reason is in that window and in the log. Usually the game was
  updated; run `./install.sh install` again.
- **The start is slow again, or the intro flickers:** the three start-up
  fixes switch themselves off when the game does not look as expected. The
  log line `start-up fixes: …` says which are on. The game is still playable.
- **More detail for a report:** create an empty file
  `TrainSimMovieMF_mod.verbose` in the game folder and reproduce the problem.

## What was tested

One automated drive each on Valve's Proton 10.0, Proton Hotfix and Proton
Experimental (11.0), and on GE-Proton 10 and 11; a ten-minute drive by hand;
all owned lines, a second route in one session, station changes, reversing
and overspeed by hand. Hardware: one desktop with a dedicated graphics card,
and one laptop with Intel integrated graphics, where the mod works but the
game itself is too slow to play.

Not tested: Steam Deck, AMD and NVIDIA variety beyond the one desktop, plain
Wine without Proton. Details and how to run the tests yourself:
[docs/TESTING.md](docs/TESTING.md).

## How it works, building it yourself

- [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md): what the game needs from its
  video DLL, and how the mod provides it.
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): building from source, layout,
  switches for testing.

```bash
./build.sh                                  # FFmpeg, then out/TrainSimMovieMF.dll
./install.sh install out/TrainSimMovieMF.dll
```

The DLLs on the
[Releases page](https://github.com/quittung/jrets-linux/releases) are built
from the tagged source by GitHub's build service; the workflow is in
`.github/workflows/`.

## Licence

MIT for this project's own code ([LICENSE](LICENSE)). The released DLL also
contains parts of FFmpeg under the LGPL; see [THIRD_PARTY.md](THIRD_PARTY.md).
