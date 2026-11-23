#!/usr/bin/env bash
# Fetch FFmpeg and cross-build the small static part of it the mod uses
# (MP4 reader and H.264 decoder only, LGPL configuration) into third_party/.
#
# Needs: x86_64-w64-mingw32-gcc, make, nasm, curl, tar, sha256sum.
# FFMPEG_TARBALL=/path/to/ffmpeg-8.1.3.tar.xz uses a local copy instead of
# downloading. The checksum is checked either way.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

VERSION=8.1.3
SHA256=7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
URL="https://ffmpeg.org/releases/ffmpeg-$VERSION.tar.xz"
# This list is the build configuration the LGPL asks us to state. It is
# repeated in THIRD_PARTY.md; keep the two the same.
CONFIGURE=(
  --arch=x86_64 --target-os=mingw32 --cross-prefix=x86_64-w64-mingw32-
  --enable-static --disable-shared --disable-programs --disable-doc
  --disable-everything --disable-autodetect --disable-network
  --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale
  --enable-decoder=h264 --enable-parser=h264 --enable-demuxer=mov
  --enable-w32threads --disable-debug --enable-pic
)

DIR="$PWD/third_party"
PREFIX="$DIR/ffmpeg"
if [[ -f "$PREFIX/lib/libavcodec.a" && "$(cat "$PREFIX/VERSION" 2>/dev/null)" == "$VERSION" ]]; then
  echo "FFmpeg $VERSION is already built in $PREFIX"
  exit 0
fi
for tool in x86_64-w64-mingw32-gcc make nasm tar sha256sum; do
  command -v "$tool" >/dev/null || { echo "missing: $tool" >&2; exit 1; }
done

mkdir -p "$DIR"
tarball="${FFMPEG_TARBALL:-$DIR/ffmpeg-$VERSION.tar.xz}"
if [[ ! -f "$tarball" ]]; then
  command -v curl >/dev/null || { echo "missing: curl" >&2; exit 1; }
  echo "downloading $URL"
  curl -fL --retry 3 -o "$tarball.part" "$URL"
  mv "$tarball.part" "$tarball"
fi
echo "$SHA256  $tarball" | sha256sum -c - >/dev/null || { echo "checksum mismatch for $tarball" >&2; exit 1; }

rm -rf "$DIR/ffmpeg-$VERSION" "$DIR/ffmpeg-build" "$PREFIX"
tar -C "$DIR" -xf "$tarball"
mkdir "$DIR/ffmpeg-build"
cd "$DIR/ffmpeg-build"
"../ffmpeg-$VERSION/configure" --prefix="$PREFIX" "${CONFIGURE[@]}"
make -j"$(nproc)" >/dev/null
make install >/dev/null
echo "$VERSION" > "$PREFIX/VERSION"
cp "../ffmpeg-$VERSION/COPYING.LGPLv2.1" "$PREFIX/"
echo "FFmpeg $VERSION built in $PREFIX"
