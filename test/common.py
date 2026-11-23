"""Things every test script needs: where the game is, whether it runs, the mod's log."""
from __future__ import annotations

import os
import re
from pathlib import Path

APPID = "2111630"
GAME_NAME = "JR EAST Train Simulator"
GAME_EXE = "JREAST_TrainSimulator.exe"
MOD_MARK = b"jreast-linux-mod:TrainSimMovieMF"
MOD_LOG = "TrainSimMovieMF_mod.log"

STEAM_LIBRARY_LISTS = (
    "~/.steam/steam/steamapps/libraryfolders.vdf",
    "~/.local/share/Steam/steamapps/libraryfolders.vdf",
    "~/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/libraryfolders.vdf",
)


def game_dir() -> Path:
    """The game folder: $GAME_DIR, or found through Steam's library list (the
    same search install.sh does)."""
    named = os.environ.get("GAME_DIR")
    if named:
        path = Path(named)
        if not (path / GAME_EXE).is_file():
            raise SystemExit(f"GAME_DIR={named} has no {GAME_EXE}")
        return path
    for listing in STEAM_LIBRARY_LISTS:
        try:
            text = Path(listing).expanduser().read_text(errors="replace")
        except OSError:
            continue
        for library in re.findall(r'^\s*"path"\s*"(.*)"\s*$', text, re.M):
            path = Path(library) / "steamapps" / "common" / GAME_NAME
            if (path / GAME_EXE).is_file():
                return path
    raise SystemExit('Could not find the game folder. Set GAME_DIR="<folder with JREAST_TrainSimulator.exe>".')


def mod_installed(game: Path) -> bool:
    try:
        return MOD_MARK in (game / "TrainSimMovieMF.dll").read_bytes()
    except OSError:
        return False


def game_pid() -> int | None:
    """The game's process. Its name is cut to 15 characters by the kernel."""
    for proc in Path("/proc").iterdir():
        if not proc.name.isdigit():
            continue
        try:
            if (proc / "comm").read_text().strip() == GAME_EXE[:15]:
                return int(proc.name)
        except OSError:
            continue
    return None


def mod_session(game: Path, since: float) -> str:
    """The last session in the mod's log, or "" if the log was not written
    since `since` (seconds since the epoch)."""
    log = game / MOD_LOG
    try:
        if log.stat().st_mtime < since:
            return ""
        text = log.read_text(errors="replace")
    except OSError:
        return ""
    start = text.rfind("\n=== session ")
    return text[start + 1:] if start >= 0 else text
