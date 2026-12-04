# How the mod works

Every factual claim here says whether it was observed (and when) or is
inferred. "The game" is JR EAST Train Simulator, Steam app 2111630; the build
looked at is 26725264 (November 2026).

## The problem

The view out of the cab is a video of the real line. The game does not play
it like a film: it asks for the frame that belongs to the train's position,
sixty times a second, forwards or backwards, at any speed including standing
still. Its video module, `TrainSimMovieMF.dll`, does this through Windows'
Media Foundation at playback rate 0, a mode Wine barely implements
(observed June 2026 on Proton 9 to 10). The result on stock Proton is a
missing, looping or stuttering route video.

Two more problems appear at start-up, both unrelated to video: a white screen
of about 2.5 minutes, and an intro that flickers against the menu.

## The idea

The game exe needs very little from its video DLL, and all of it is expressed
in frame numbers. So the mod is a different DLL with the same name and the
same functions, which decodes the route video itself and hands the game the
frames it asks for. Media Foundation's rate-0 mode is not involved at all.

The route files are encrypted. The mod does not decrypt them itself and does
not know the key: it loads the game's original DLL (kept in the game folder
as `TrainSimMovieMF_orig.dll`) and reads the files through the original's own
stream object.

## What the game calls

The original exports 18 functions; the game exe imports 11 of them. Observed
on 2026-11-22 by logging one session through a pass-through DLL (Hachikō
line, 65 s, 3,926 rendered frames; all calls came from one thread):

| Order | Call | Arguments seen | Notes |
|---|---|---|---|
| 1 | `InitializeMF()` | | not called until the first route loads |
| 2 | `CreateMediaSession(p, 8)` | a pointer, probably the D3D11 device; 8 | |
| 3 | `LoadMovieMediaSession(path, flag)` | Windows path of the route file; flag 1 = encrypted | |
| 4 | `AllocateSampleMediaSession(1920, 1080, 18)` | width, height, a count | |
| 5 | `GetKeyFrameInterval()`, `GetTotalFrameNo()` | | 30 and 44,673 for Hachikō |
| 6 | `JumpMediaSession(77)` | start frame of the route | may block |
| 7 | every rendered frame: `UpdateSamplePoolMediaSession(n)`, `SetSRV(context, a, a+1)` | `n` is the position; `a` is `n` or `n-1` | must return at once |
| 8 | `ShutdownMF()`, `UninitializeMF()` | at exit | |

In `SetSRV` the game expects four textures bound for its pixel shader:
brightness and colour of frame `a` in slots 0 and 1, of frame `a+1` in slots 2
and 3. If a frame is not available, the previous textures stay.
`UpdateSamplePoolMediaSession(n)` is the only advance notice of where the
game is heading.

## The parts

| File | What it does |
|---|---|
| `src/dll.c` | The exported functions. `UpdateSamplePoolMediaSession` moves the decoder's target; `SetSRV` uploads the two frames into textures on the game's device and binds them |
| `src/decoder.c` | FFmpeg (MP4 reader and H.264 decoder only) on a background thread. Keeps a window of decoded frames around the game's position: 48 ahead in the direction of travel, 8 behind. The direction turns only after the position has gone 4 frames back, so a standing train whose position flickers by a frame does not turn the window round. Seeks only when a needed frame is behind the decoder or far ahead. The cache holds the window plus the file's longest keyframe gap, so a seek backwards does not overwrite the frames on screen |
| `src/orig_stream.c` | Loads the game's original DLL, builds its decrypting stream object, reads through it in 256 KiB chunks on a thread of its own, keeping about 8 s of the file read ahead in the direction of travel |
| `src/startup.c` | The three start-up fixes |
| `src/log.c` | The log |
| `src/tests/` | Programs that exercise decryption and decoding without the game |

Measured on the development machine (2026-11-22/23): a route opens in about
80 ms, decoding runs at 800 to 1,000 frames per second while busy on 12
threads (about 100 on one) against a peak demand of about 140, and the frame
cache is about 300 MB (96 frames) for files with a keyframe every 30 frames
and about 380 MB (123 frames) for the Tōkaidō Atami–Tokyo file, which has
one every 59 (2026-11-24).

## Borrowing the decryption

Read from a decompile of the original on 2026-11-22: while loading a movie the
original builds a small stream object (0x70 bytes: two method tables, the file
path, a file handle, the size, a lock and an "encrypted" flag) and hands it
to Media Foundation. There is no hidden state. The mod builds the same object,
points it at the original's two method tables, and calls its "set position"
and "read" methods. The code that holds the key runs inside the original, as
it always did.

**Recognising the original.** The mod uses no fixed addresses and no file
hash. On each route load it:

1. finds the class name `ByteStream2@DX11VideoSampler` in the loaded original
   and follows the compiler's type information to the class's two method
   tables;
2. checks that the table slots point into the DLL's code;
3. checks five short instruction patterns in the methods it calls, which use
   the object's fields at offsets 0x20, 0x28, 0x30, 0x40 and 0x68, so the
   object built by hand has the layout that code expects;
4. runs every call into the original under a guard that turns a crash there
   into a failed read; after such a crash the original is not called again
   for that route.

Those patterns (four bytes each) and the class name are the only things in
this repository taken from the game's binary. If steps 1 to 3 fail, the route
does not load and the log says why. Checked offline on 2026-11-22: the real
original passes; a copy with a different hash passes; a copy with one field
offset changed, the mod's own DLL and an unrelated DLL are refused; a forced
crash is survived. A rebuilt original from the game's developer has not been
seen, so how the checks fare against a different compiler is unknown; they
fail towards "not usable".

## The start-up fixes

Done by redirecting a few functions the game exe imports, when the mod's DLL
is loaded. No addresses in the exe are assumed.

1. **White screen (DLL keeping).** At start-up the game loads and frees its
   resource DLLs about 2,300 times. Windows makes that cheap; Wine re-reads
   and re-prepares the file every time (observed June and November 2026).
   The mod swallows `FreeLibrary` for DLLs from the game folder that export
   no functions, which are pure data containers (224 of the game's 232), and
   releases each for real after 3 s without use. When the game asks by bare
   file name for a DLL and the file Windows would find is not the kept one
   of that name (the game has twelve `Station.dll`), the kept ones of that
   name are released first. Measured 2026-11-22: start-up load 30 s instead
   of 168 s. Measured 2026-11-23: with 3 s the kept DLLs cost little memory
   (peak 9.8 GB resident against 10.6 GB with 30 s) and start-up is no
   slower within run-to-run spread.
2. **Intro flicker.** The game's render window is created without
   `WS_CLIPCHILDREN`; the mod adds it.
3. **Loading panel.** During the remaining stall the game does not draw. A
   small thread draws a progress bar onto its window, estimated from how long
   loading took last time (kept in `TrainSimMovieMF_mod.state`). It draws
   only while the game has not looked at its window messages for 0.5 s, and
   ends when the game's message loop runs again.

## Fail-safe behaviour

Rule: only the route video is essential. Everything else may switch itself
off, says so in the log, and the game stays playable.

| Part | What switches it off | What happens then |
|---|---|---|
| White-screen fix | the game's unload call is not found; the release thread cannot start; `JREAST_MOD_NO_STARTUP_FIXES=1` | slow start, nothing else |
| Intro fix | the window-creation call is not found; the render window's class name changed | intro may flicker |
| Loading panel | no way to tell when loading ends; `JREAST_MOD_NO_LOADING_SCREEN=1` | no panel. When a load outlasts the estimate, the percentage gives way to a moving block; after 300 s the panel says "Still loading, far longer than usual" and stops updating |
| Route video | original DLL missing or not usable, movie unreadable | the route does not load; the game shows its own "Call failed" window, and the mod adds one that gives the reason |
| Video textures | the driver refuses NV12 textures | separate brightness and colour textures are used (one log line); if those fail too, one `problem:` line and blank video until the next route |
| Log | folder not writable, disk full, old log unreadable | no log, or a fresh one; nothing else changes |

Tested 2026-11-23: the texture fallback (forced, see DEVELOPMENT.md), the
refused route (original moved away), the loading panel's overrun states (with
a shortened limit). Not provoked: a start-up fix switching itself off, a
driver really refusing NV12, a crash inside the original in the live game
(only offline).

## The log

`TrainSimMovieMF_mod.log` in the game folder: one file, sessions appended,
the last five kept. Times are seconds since the game process started.

```
=== session 2026-11-22 22:18:26 | mod <version> | GE-Proton10-30 | Wine 10.0
           game exe e3ec3caa9c29, original DLL 97cb48941f31 (known)
    35.10  start-up fixes: white-screen fix on, intro fix applied, loading panel on
    35.10  initial load took 34.1 s (last time 33.9 s)
    73.23  route 318_hachiko_..._enc.mp4: 1920x1080, 59.94 frames/s, 44673 frames, keyframes up to 30 apart, cache 96 frames
    73.60  route video on screen
   138.24  route closed: 3726 draws in 65 s, 0 missing frames (longest run 0 draws), smallest forward lead 44 frames, 1 seeks, 2005 frames decoded at 1.1 ms each (895 frames/s while busy), longest wait for file data 14 ms, slowest disk read 14 ms
   138.34  DLL keeping: 2033 unloads deferred, 3 released on a name clash, 82 released after idling, 2 still kept; at most 35 DLLs kept at once (1274 MB of address space)
```

- While a route runs, a `route so far: …` line with the same figures is
  rewritten in place every 10 s, so the numbers survive a crash or a killed
  game.
- "Missing frames" counts draws for which the frame the game asked for was
  not ready. "Smallest forward lead" is how many decoded frames were ahead of
  the one on screen.
- The second line gives the first 12 digits of the SHA-256 of the game exe
  and of the original DLL. For the original it says `known` or `not the
  version the mod was developed with`; that is a note only, whether the DLL
  can be used is decided from its contents.
- "Slowest disk read" is the longest a single 256 KiB read of the route file
  took; "longest wait for file data" is the longest the decoder was held up
  by one. Reading ahead keeps the two apart: the disk may pause, the decoder
  should not notice. Both figures in the sample line are made up.
- When the video stands still for 30 draws or more (half a second), a
  `problem:` line says so, and the line after it says where the decoder's
  time went in the seconds before: waiting for file data, decoding, storing
  frames, waiting for the game to copy frames, seeking, and idle. Added
  2026-12-04 and seen in a live game the same evening, on the Keihin-Tōhoku
  line: the stalls were single reads of the route file taking 0.9 to 1.2 s
  while Steam was writing a large download to the same disk; decoding took
  0.06 s of the same 2.8 s.
- Reading ahead (2026-12-04, after those stalls): 128 chunks, 32 MB, about
  8 s of video at the recorded speed, ahead of the last read in the direction
  of travel, and 16 chunks the other way. If a chunk nobody has asked for yet
  cannot be read, reading ahead switches itself off for the route and the
  summary line says so. Checked in the offline test with a disk made to pause
  for 1 s about every 4 s: 36 to 42 of 900 draws missed a frame without
  reading ahead, none with it, also at double speed and in reverse. One
  live drive (2026-12-05, Keihin-Tōhoku, 11 min): no missing frame, slowest
  disk read 262 ms, longest wait for file data 17 ms; the disk did not pause
  for a full second in that drive, so that case is shown offline only.
- Lines starting with `problem:` report what went wrong.
- Route file names are logged without their folder, and of the Proton path
  only the last component.
- Verbose mode: an empty file `TrainSimMovieMF_mod.verbose` next to the DLL,
  or `JREAST_MOD_VERBOSE=1`. About 100 KB per hour.

## Known oddities that are the game's

- **Faint horizontal seams in the outside view**, most visible as a small
  kink in the rails. The game draws the video in eight horizontal bands and
  repeats one picture row at each band boundary. Observed 2026-11-22 with the
  original DLL as well as with the mod. Whether it happens on Windows was not
  checked.
- **"Movie file NOT FOUND" once in a while with the original DLL** under
  Wine: a timing race in the original at route load (seen once, 2026-11-22).
  The mod does not go through that code.
