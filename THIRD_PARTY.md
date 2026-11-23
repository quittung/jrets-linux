# Third-party software in the released DLL

The source in this repository is under the MIT licence (see `LICENSE`). The
released `TrainSimMovieMF.dll` additionally contains parts of one third-party
library, linked statically.

## FFmpeg

- **What:** libavformat, libavcodec and libavutil from FFmpeg 8.1.3, reduced
  to the MP4 reader and the H.264 decoder.
- **Licence:** GNU Lesser General Public License, version 2.1 or later. The
  text is in `COPYING.LGPLv2.1` in each release archive, and in the FFmpeg
  source. No GPL or non-free parts of FFmpeg are enabled.
- **Source:** <https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz>, unmodified
  (SHA-256 `7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3`).
- **Build configuration:**

  ```
  --arch=x86_64 --target-os=mingw32 --cross-prefix=x86_64-w64-mingw32-
  --enable-static --disable-shared --disable-programs --disable-doc
  --disable-everything --disable-autodetect --disable-network
  --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale
  --enable-decoder=h264 --enable-parser=h264 --enable-demuxer=mov
  --enable-w32threads --disable-debug --enable-pic
  ```

- **Rebuilding with a different FFmpeg:** `scripts/build-ffmpeg.sh` fetches
  and builds the library exactly as above, and `build.sh` links the DLL
  against whatever is in `third_party/ffmpeg`. Change the version or put your
  own build there, and run `./build.sh`.

H.264 is covered by patents in some countries. This project ships a decoder
only, in source and binary form, free of charge; whether that needs a licence
where you live is for you to judge.
