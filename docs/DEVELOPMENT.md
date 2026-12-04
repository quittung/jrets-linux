# Development

## Layout

| Path | What |
|---|---|
| `src/` | The mod: one DLL, C, no dependencies beyond FFmpeg |
| `src/tests/` | Test programs that run without the game |
| `build.sh` | Builds FFmpeg if needed, then `out/TrainSimMovieMF.dll` and `out/tests/` |
| `scripts/build-ffmpeg.sh` | Fetches FFmpeg 8.1.3 (checksum pinned) and builds the part the mod uses into `third_party/` |
| `scripts/package.sh` | Makes the release archive |
| `install.sh` | Installs, uninstalls, reports status. Shipped in the release archive too |
| `test/` | Offline test and live drive test, see [TESTING.md](TESTING.md) |
| `.github/workflows/build.yml` | Builds on every push; on a version tag also publishes the release |

`out/`, `third_party/`, `test/runs/` and `test/local/` are not in git.

## Building

Needs `x86_64-w64-mingw32-gcc` (mingw-w64), `make`, `nasm`, `curl`, `tar` and
`zip`. On Fedora: `dnf install mingw64-gcc nasm make zip`; on Debian and
Ubuntu: `apt install gcc-mingw-w64-x86-64 nasm make zip`.

```bash
./build.sh
./install.sh install out/TrainSimMovieMF.dll
```

The first build downloads and compiles FFmpeg, which takes a few minutes;
later builds take seconds. `build.sh` fails if the DLL imports anything other
than the six system DLLs every Proton has.

## Rules for changes

- **The key stays where it is.** The route key and IV are constants in the
  game's binaries. Nothing here may extract, print or store them, and no
  decompiled game code goes into this repository.
- **Only the route video is essential.** Any other part must switch itself
  off cleanly when something is not as expected, and say so in the log.
- **No fixed addresses.** Things in the game's binaries are found by what
  they contain or by the exe's import table.
- **No artwork.** Tests must not ship pictures from the game; see how
  `test/drive_test.py` gets its line tile.
- **Docs say how we know.** Each factual claim states whether it was observed
  (and when) or inferred.

## Switches

Files next to the DLL in the game folder (empty files, the name is the
switch), or environment variables in the game's Steam launch options:

| Switch | Effect |
|---|---|
| `TrainSimMovieMF_mod.verbose`, `JREAST_MOD_VERBOSE=1` | detailed log |
| `TrainSimMovieMF_mod.planar` | use the fallback texture format even if the normal one works |
| `TrainSimMovieMF_mod.debug` | replace the video by a diagonal-stripe test picture |
| `JREAST_MOD_NO_LOADING_SCREEN=1` | no loading panel |
| `JREAST_MOD_NO_STARTUP_FIXES=1` | none of the three start-up fixes |

`EXTRA_CFLAGS=-DLOADING_MAX_MS=20000 ./build.sh` builds a DLL whose loading
panel gives up after 20 s instead of 300 s, to see that state.

`./install.sh uninstall` removes the switch files along with the log.

## Releasing

1. Run both tests ([TESTING.md](TESTING.md)).
2. Tag: `git tag v0.1.0 && git push origin v0.1.0`.
3. The workflow builds FFmpeg and the DLL from the tag, runs
   `scripts/package.sh`, and attaches `jrets-linux-v0.1.0.zip` to a
   GitHub release, which shows its SHA-256. The release text is
   `.github/release-notes.md` (the short install steps) followed by
   GitHub's generated changelog.

The archive holds the DLL, `install.sh`, the README, `LICENSE`,
`THIRD_PARTY.md` and FFmpeg's LGPL text.
