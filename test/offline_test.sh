#!/usr/bin/env bash
# Offline checks, without starting the game: borrow the game's decryption for
# one route file, decode frames, play at the game's pace forwards and
# backwards, and survive a forced crash inside the game's DLL.
#
# Needs your installed copy of the game and a Wine to run the test programs:
# any Proton's will do and is found by itself. To name things yourself:
#   WINE=/path/to/wine  GAME_DIR="/path/to/JR EAST Train Simulator"  MOVIE=/path/to/route.mp4
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
[[ -f out/tests/frame_test.exe ]] || ./build.sh

game="$(python3 -c 'import sys; sys.path.insert(0, "test"); import common; print(common.game_dir())')"
orig="$game/TrainSimMovieMF_orig.dll"
# Without the mod installed, the game's DLL is still under its own name.
[[ -f "$orig" ]] || orig="$game/TrainSimMovieMF.dll"
grep -aqF 'CWorkItem@ByteStream2@DX11VideoSampler' "$orig" || { echo "the game's own video DLL was not found in $game" >&2; exit 1; }
movie="${MOVIE:-$(ls "$game"/SimDATA/Movie/*hachiko*_enc.mp4 2>/dev/null | head -1)}"
[[ -n "$movie" ]] || movie="$(ls "$game"/SimDATA/Movie/*_enc.mp4 | head -1)"

wine="${WINE:-}"
if [[ -z "$wine" ]]; then
  for candidate in "$(dirname "$game")"/Proton*/files/bin/wine \
                   "$HOME"/.steam/root/compatibilitytools.d/*/files/bin/wine \
                   "$HOME"/.steam/steam/steamapps/common/Proton*/files/bin/wine; do
    [[ -x "$candidate" ]] && wine="$candidate"
  done
fi
[[ -n "$wine" ]] || wine="$(command -v wine || true)"
[[ -n "$wine" ]] || { echo "no Wine found; set WINE=/path/to/wine" >&2; exit 1; }

work="$PWD/test/runs/offline"
mkdir -p "$work/frames"
export WINEPREFIX="$work/prefix" WINEDEBUG=-all
echo "wine:  $wine"
echo "movie: $(basename "$movie")"

log="$work/offline_test.log"
{
  "$wine" out/tests/stream_test.exe "$orig" "$movie" 1 break
  "$wine" out/tests/frame_test.exe "$orig" "$movie" "$work/frames"
} 2>&1 | tr -d '\r' | tee "$log"

fail=0
check() { grep -qE "$1" "$log" || { echo "FAIL: $2"; fail=1; }; }
check '^OK: decrypted MP4 header'                 "the route file was not decrypted"
check '^OK: crash survived'                       "a crash inside the game's DLL was not survived"
# The paced runs start right after a jump, before the window of decoded
# frames has filled, so a few late frames at the start are accepted (on the
# development machine, 2026-11-24: 0 forwards, 0 to 5 backwards, 1 or 2
# missing while creeping).
check '^paced playback of 600 frames: [0-9] not ready' "more than 9 frames were late in forward playback"
check '^paced reverse of 300 frames: [0-9] not ready' "more than 9 frames were late in reverse playback"
check '^creeping with slips: [0-9] of 600'         "more than 9 draws missed a frame while creeping"
# Standing with the position flickering must not turn the window round.
check '^standing with flicker: 0 of 300 draws missing a frame; seeks=[0-2]$' \
                                                  "standing with a flickering position missed frames or kept seeking"
# A disk that pauses for a second every few seconds must not reach the
# picture (without reading ahead, about 60 draws miss; that line is printed
# for comparison and not checked).
check '^slow disk, reading ahead: [0-9] of 900'    "more than 9 draws missed a frame on a pausing disk"
check '^slow disk at double speed, reading ahead: [0-9] of 900' "more than 9 draws missed a frame on a pausing disk at double speed"
check '^slow disk in reverse, reading ahead: [0-9] of 600' "more than 9 draws missed a frame on a pausing disk in reverse"
check '^file: .* reading ahead on$'                "reading ahead switched itself off"
grep -q '^FAIL' "$log" && fail=1
[[ $fail == 0 ]] && echo PASS || echo FAIL
exit $fail
