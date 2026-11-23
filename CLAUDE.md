# jrets-linux

Unofficial mod that makes JR EAST Train Simulator (Steam app `2111630`) run
under Proton: a replacement for the game's video DLL. This is the public
release tree. Start with [README.md](README.md), then
[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Rules

- **The route key and IV are in the game's binaries. Never extract, print or
  store them.** No decompiled game code and no game artwork in this repo.
- **Only the route video is essential.** Every other part switches itself off
  cleanly when something is not as expected, and says so in the log.
- **No fixed addresses, no machine-specific paths.** Everything must work from
  a fresh clone on someone else's machine.
- **Test before saying it works:** `test/offline_test.sh`, then
  `test/drive_test.py` ([docs/TESTING.md](docs/TESTING.md)). The live test
  starts the game through Steam and types into it.
- **Docs say how we know:** each factual claim states whether it was observed
  (and when) or inferred. Keep them short.
- Changing `scripts/build-ffmpeg.sh` (version, configuration) means changing
  `THIRD_PARTY.md` to match.
- Nothing is pushed or released without the owner's say-so.
