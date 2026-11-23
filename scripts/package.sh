#!/usr/bin/env bash
# Make the release archive a player downloads: out/jrets-linux-<version>.zip
# with the DLL, the install script, the README and the licence texts.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
version="${1:-$(git describe --tags --always --dirty 2>/dev/null || echo unversioned)}"
[[ -f out/TrainSimMovieMF.dll ]] || MOD_VERSION="$version" ./build.sh
name="jrets-linux-$version"
rm -rf "out/$name" "out/$name.zip"
mkdir -p "out/$name"
cp out/TrainSimMovieMF.dll install.sh README.md LICENSE THIRD_PARTY.md "out/$name/"
cp third_party/ffmpeg/COPYING.LGPLv2.1 "out/$name/"
(cd out && zip -qr "$name.zip" "$name")
(cd out && sha256sum "$name.zip" > "$name.zip.sha256")
echo "out/$name.zip"
