#!/usr/bin/env bash
# Build the mod's TrainSimMovieMF.dll into out/, and the offline test programs
# into out/tests/. Builds FFmpeg first if it is not there yet.
#
# Needs: x86_64-w64-mingw32-gcc, plus what scripts/build-ffmpeg.sh needs.
# EXTRA_CFLAGS is added to the compiler flags (e.g. -DLOADING_MAX_MS=20000).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
scripts/build-ffmpeg.sh
FF="$PWD/third_party/ffmpeg"
CC=x86_64-w64-mingw32-gcc
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter -I$FF/include ${EXTRA_CFLAGS:-}"
LIBS="-L$FF/lib -lavformat -lavcodec -lavutil -lbcrypt -lole32 -lgdi32 -luser32"
VERSION="${MOD_VERSION:-$(git describe --tags --always --dirty 2>/dev/null || echo unversioned)} built $(date -u +%F)"
mkdir -p out/tests
cd src
$CC $CFLAGS -shared -static -DMOD_VERSION="\"$VERSION\"" -o ../out/TrainSimMovieMF.dll \
    dll.c decoder.c orig_stream.c startup.c log.c replacement.def $LIBS
$CC $CFLAGS -municode -static -o ../out/tests/stream_test.exe tests/stream_test.c orig_stream.c
for t in frame_test scan_test dump_frames; do
  $CC $CFLAGS -municode -static -o ../out/tests/$t.exe tests/$t.c decoder.c orig_stream.c $LIBS
done
cd ..
# The DLL must depend on nothing but what every Proton has.
deps="$(x86_64-w64-mingw32-objdump -p out/TrainSimMovieMF.dll | sed -n 's/.*DLL Name: //p' | tr 'A-Z' 'a-z' | sort | tr '\n' ' ')"
echo "imports: $deps"
for d in $deps; do
  case "$d" in bcrypt.dll|gdi32.dll|kernel32.dll|msvcrt.dll|ole32.dll|user32.dll) ;;
    *) echo "unexpected import: $d" >&2; exit 1 ;;
  esac
done
grep -aq 'jreast-linux-mod:TrainSimMovieMF' out/TrainSimMovieMF.dll || { echo "marker text missing from the DLL" >&2; exit 1; }
echo "built out/TrainSimMovieMF.dll ($(stat -c %s out/TrainSimMovieMF.dll) bytes, $VERSION)"
