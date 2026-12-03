#!/usr/bin/env bash
# Swap the game's TrainSimMovieMF.dll for the mod's, keeping the game's own as
# TrainSimMovieMF_orig.dll in the same folder (the mod needs it there).
#
#   install.sh                     the same as "install"
#   install.sh install [mod dll]   put the mod in place (default: the
#                                  TrainSimMovieMF.dll next to this script)
#   install.sh uninstall           put the game's DLL back and remove every
#                                  file the mod created
#   install.sh status              say what is in the game folder; changes nothing
#
# The game folder is found through Steam's library list. To name it yourself:
#   GAME_DIR="/path/to/JR EAST Train Simulator" install.sh install
#
# A game update or Steam's "verify integrity of game files" puts the game's
# DLL back. Run install again afterwards.
set -euo pipefail

GAME_NAME="JR EAST Train Simulator"
# Text inside our DLL (dll.c), and text inside the game's that ours does not contain.
OUR_MARK="jreast-linux-mod:TrainSimMovieMF"
GAME_MARK="CWorkItem@ByteStream2@DX11VideoSampler"
# The game DLL the mod was developed with. Others may work: the mod checks the
# DLL itself when a route loads. This is only for the warning below.
KNOWN_ORIG=97cb48941f318eaf61714e66816219004dba6c309dd050bcec38eef8e991430f
# Everything the mod writes or reads next to the DLL.
MOD_FILES=(TrainSimMovieMF_mod.log TrainSimMovieMF_mod.state TrainSimMovieMF_mod.verbose
           TrainSimMovieMF_mod.debug TrainSimMovieMF_mod.planar)

die() { echo "$*" >&2; exit 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }
is_ours() { [[ -f "$1" ]] && grep -aqF "$OUR_MARK" "$1"; }
is_game() { [[ -f "$1" ]] && ! is_ours "$1" && grep -aqF "$GAME_MARK" "$1"; }

find_game() {
  local vdf lib
  if [[ -n "${GAME_DIR:-}" ]]; then echo "$GAME_DIR"; return; fi
  if [[ -f ./JREAST_TrainSimulator.exe ]]; then pwd; return; fi
  for vdf in "$HOME/.steam/steam/steamapps/libraryfolders.vdf" \
             "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf" \
             "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/libraryfolders.vdf"; do
    [[ -f "$vdf" ]] || continue
    while IFS= read -r lib; do
      if [[ -f "$lib/steamapps/common/$GAME_NAME/JREAST_TrainSimulator.exe" ]]; then
        echo "$lib/steamapps/common/$GAME_NAME"; return
      fi
    done < <(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$vdf")
  done
  return 1
}

game_running() {
  local d
  for d in /proc/[0-9]*; do
    [[ "$(cat "$d/comm" 2>/dev/null)" == JREAST_TrainSim ]] && return 0
  done
  return 1
}

# What is in the game folder, as one word.
state() {
  if is_ours "$LIVE"; then
    if is_game "$ORIG"; then echo installed; else echo broken; fi
  elif is_game "$LIVE"; then
    if [[ -e "$ORIG" ]]; then echo restored; else echo clean; fi
  elif [[ -e "$LIVE" ]]; then echo foreign
  else echo missing; fi
}

warn_unknown() {
  [[ "$(sha "$1")" == "$KNOWN_ORIG" ]] && return 0
  echo "Note: the game's TrainSimMovieMF.dll ($(sha "$1" | cut -c1-12)) is not the version the mod was developed with." >&2
  echo "      The mod checks it when a route loads. If route video does not appear, look at" >&2
  echo "      TrainSimMovieMF_mod.log in the game folder, and run '$0 uninstall' to go back." >&2
}

cmd="${1:-install}"
case "$cmd" in install|uninstall|status) ;; *) die "usage: install.sh {install [mod dll]|uninstall|status}" ;; esac

GAME="$(find_game)" || die "Could not find the game folder. In Steam: right-click the game, Manage, Browse local files;
then run:  GAME_DIR=\"<that folder>\" $0 $cmd"
[[ -f "$GAME/JREAST_TrainSimulator.exe" ]] || die "No JREAST_TrainSimulator.exe in $GAME; that is not the game folder."
LIVE="$GAME/TrainSimMovieMF.dll"
ORIG="$GAME/TrainSimMovieMF_orig.dll"

if [[ "$cmd" != status ]] && game_running; then
  die "The game is running. Close it first: replacing its DLL under it can corrupt the running session."
fi

# Everything is looked at before anything is changed.
now="$(state)"
case "$cmd" in
  install)
    new="${2:-$(dirname "${BASH_SOURCE[0]}")/TrainSimMovieMF.dll}"
    [[ -f "$new" ]] || die "No such file: $new"
    is_ours "$new" || die "$new is not the mod's DLL; not touching anything."
    case "$now" in
      installed)                      # replacing an earlier version of the mod
        warn_unknown "$ORIG" ;;
      clean)                          # first install
        warn_unknown "$LIVE"
        mv "$LIVE" "$ORIG" ;;
      restored)                       # the game was updated or verified: its DLL is back,
        warn_unknown "$LIVE"          # and the copy we kept belongs to the older game version
        mv -f "$LIVE" "$ORIG" ;;
      broken)
        die "The mod's DLL is in place but the game's own (TrainSimMovieMF_orig.dll) is missing or not recognisable.
In Steam: Properties, Installed Files, Verify integrity of game files. Then run install again." ;;
      foreign)
        die "TrainSimMovieMF.dll in the game folder is neither the game's nor the mod's ($(sha "$LIVE" | cut -c1-12)); not touching anything.
If another mod put it there, remove that first, or verify the game files in Steam." ;;
      missing)
        die "The game folder has no TrainSimMovieMF.dll. Verify the game files in Steam, then run install again." ;;
    esac
    cp -f "$new" "$LIVE"
    echo "Mod installed in $GAME"
    echo "  TrainSimMovieMF.dll       the mod ($(sha "$LIVE" | cut -c1-12))"
    echo "  TrainSimMovieMF_orig.dll  the game's own ($(sha "$ORIG" | cut -c1-12))"
    ;;
  uninstall)
    case "$now" in
      installed) mv -f "$ORIG" "$LIVE"; echo "The game's own DLL is back in place." ;;
      restored)  rm -f "$ORIG"; echo "The game's own DLL was already in place; removed the leftover copy." ;;
      clean)     echo "The mod is not installed." ;;
      broken)
        rm -f "$LIVE"
        echo "Removed the mod's DLL. The game's own was not there to put back:"
        echo "in Steam, verify the integrity of the game files to get it again." ;;
      foreign|missing)
        echo "TrainSimMovieMF.dll is neither the game's nor the mod's; left as it is." >&2 ;;
    esac
    for f in "${MOD_FILES[@]}"; do rm -f "$GAME/$f"; done
    ;;
  status)
    echo "Game folder: $GAME"
    case "$now" in
      installed) echo "Mod installed: mod $(sha "$LIVE" | cut -c1-12), game's own DLL $(sha "$ORIG" | cut -c1-12)$([[ "$(sha "$ORIG")" == "$KNOWN_ORIG" ]] && echo " (known)" || echo " (not the version the mod was developed with)")" ;;
      clean)     echo "No mod: the game's own DLL is in place ($(sha "$LIVE" | cut -c1-12))" ;;
      restored)  echo "No mod: the game's own DLL is back in place (game update or verify); a leftover copy from an earlier install is beside it. Run install to put the mod back." ;;
      broken)    echo "Broken: the mod's DLL is in place but the game's own is missing. Verify the game files in Steam, then install again." ;;
      foreign)   echo "Unknown: TrainSimMovieMF.dll is neither the game's nor the mod's." ;;
      missing)   echo "Unknown: no TrainSimMovieMF.dll in the game folder." ;;
    esac
    ;;
esac
