/* Offline check of decryption + decoding: dump frames as raw NV12 and time
 * sequential playback and jumps.
 * Usage: frame_test.exe <original dll> <movie> <out dir> */
#include "../decoder.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static void dump(struct decoder *d, int frame, const WCHAR *dir)
{
    const struct decoder_info *in = decoder_get_info(d);
    uint8_t *buf = malloc(in->width * in->height * 3 / 2);
    WCHAR path[MAX_PATH];
    DWORD t0 = GetTickCount(), written;
    HANDLE f;
    int ok;

    decoder_set_target(d, frame);
    ok = decoder_wait_frame(d, frame, 10000)
            && decoder_copy_frame(d, frame, buf, in->width, in->width * in->height);
    printf("frame %d: %s after %lu ms\n", frame, ok ? "ok" : "MISSING", GetTickCount() - t0);
    if (ok)
    {
        swprintf(path, MAX_PATH, L"%ls\\frame_%05d.nv12", dir, frame);
        f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        WriteFile(f, buf, in->width * in->height * 3 / 2, &written, NULL);
        CloseHandle(f);
    }
    free(buf);
}

/* Play `draws` draws at the game's pace from `start`, `step` frames per
 * draw, on a disk that pauses for a second about every four. Returns the
 * number of draws whose frame was not ready. */
static int play_on_slow_disk(struct decoder *d, struct orig_stream *s, int start, int draws, int step, int readahead)
{
    int i, missed = 0;
    DWORD t0;

    orig_stream_test_stall(s, 0, 0);
    orig_stream_test_readahead(s, readahead);
    decoder_set_target(d, start);
    decoder_wait_frame(d, start, 10000);
    Sleep(1500);    /* let the windows fill, as they have in steady travel */
    t0 = GetTickCount();
    /* The first two seconds are travel on a good disk and are not counted:
     * going backwards, the windows have to turn round first. */
    for (i = -120; i < draws; i++)
    {
        int f = start + (i + 120) * step;
        if (i == 0) orig_stream_test_stall(s, 3000, 1000);
        decoder_set_target(d, f);
        while (GetTickCount() - t0 < (DWORD)((i + 120) * 1001 / 60)) Sleep(1);
        if (!decoder_wait_frame(d, f, 0) && i >= 0) missed++;
    }
    orig_stream_test_stall(s, 0, 0);
    orig_stream_test_readahead(s, 1);
    return missed;
}

int wmain(int argc, WCHAR **argv)
{
    struct orig_stream *s;
    struct decoder *d;
    const struct decoder_info *in;
    int i, decoded, seeks, seeks0, lo, hi, missed = 0, first_late = -1, last_late = -1;
    DWORD t0;

    if (argc < 4) { printf("usage: frame_test <orig dll> <movie> <out dir>\n"); return 2; }
    if (!(s = orig_stream_open(argv[1], argv[2], 1))) { printf("stream: %s\n", orig_stream_error()); return 1; }
    t0 = GetTickCount();
    if (!(d = decoder_open(s))) { printf("decoder: %s\n", decoder_error()); return 1; }
    in = decoder_get_info(d);
    printf("opened in %lu ms: %dx%d %.3f fps, %d frames, keyframe interval %d, longest gap %d, cache %d frames\n",
            GetTickCount() - t0, in->width, in->height, in->fps, in->total_frames, in->keyframe_interval,
            in->longest_keyframe_gap, in->cache_frames);

    dump(d, 77, argv[3]);
    dump(d, 20000, argv[3]);     /* far jump */
    dump(d, 1500, argv[3]);      /* jump back */

    /* Play 600 frames at the game's pace of one frame per 16.7 ms. */
    t0 = GetTickCount();
    for (i = 0; i < 600; i++)
    {
        int f = 1500 + i;
        decoder_set_target(d, f);
        while (GetTickCount() - t0 < (DWORD)(i * 1001 / 60)) Sleep(1);
        if (!decoder_wait_frame(d, f, 0)) { if (!missed) first_late = i; last_late = i; missed++; }
    }
    decoder_stats(d, &decoded, &seeks, &lo, &hi);
    printf("paced playback of 600 frames: %d not ready in time; decoded=%d seeks=%d cache=%d..%d\n",
            missed, decoded, seeks, lo, hi);
    if (missed) printf("  late ones between draw %d and draw %d\n", first_late, last_late);

    /* Reverse at the game's pace: 300 frames backwards. */
    decoder_set_target(d, 3000);
    decoder_wait_frame(d, 3000, 5000);
    missed = 0;
    t0 = GetTickCount();
    for (i = 0; i < 300; i++)
    {
        int f = 3000 - i;
        decoder_set_target(d, f);
        while (GetTickCount() - t0 < (DWORD)(i * 1001 / 60)) Sleep(1);
        if (!decoder_wait_frame(d, f, 0)) missed++;
    }
    decoder_stats(d, &decoded, &seeks, &lo, &hi);
    printf("paced reverse of 300 frames: %d not ready in time; decoded=%d seeks=%d\n", missed, decoded, seeks);

    /* Creeping to a stop, as at a platform: the position moves forward a
     * frame every few draws and now and then slips back by one. Each slip
     * turns the window round, and on a movie with far-apart keyframes the
     * seek that follows must not push the frames on screen out of the cache. */
    decoder_set_target(d, 8000);
    decoder_wait_frame(d, 8000, 5000);
    missed = 0;
    decoder_stats(d, &decoded, &seeks0, &lo, &hi);
    {
        int f = 8000, draw = 0;
        t0 = GetTickCount();
        for (i = 0; i < 600; i++)
        {
            if (i % 30 == 29) f--;              /* slip back */
            else if (i % 3 == 0) f++;           /* creep on */
            decoder_set_target(d, f);
            while (GetTickCount() - t0 < (DWORD)(draw * 1001 / 60)) Sleep(1);
            draw++;
            if (!decoder_wait_frame(d, f, 0) || !decoder_wait_frame(d, f + 1, 0)) missed++;
        }
    }
    decoder_stats(d, &decoded, &seeks, &lo, &hi);
    printf("creeping with slips: %d of 600 draws missing a frame; seeks=%d\n", missed, seeks - seeks0);

    /* Standing at a platform with the position flickering between two
     * frames: every flicker turns the window round. */
    decoder_set_target(d, 12000);
    decoder_wait_frame(d, 12000, 5000);
    Sleep(500);
    missed = 0;
    decoder_stats(d, &decoded, &seeks0, &lo, &hi);
    t0 = GetTickCount();
    for (i = 0; i < 300; i++)
    {
        int f = 12000 - (i & 1);
        decoder_set_target(d, f);
        while (GetTickCount() - t0 < (DWORD)(i * 1001 / 60)) Sleep(1);
        if (!decoder_wait_frame(d, f, 0) || !decoder_wait_frame(d, f + 1, 0)) missed++;
    }
    decoder_stats(d, &decoded, &seeks, &lo, &hi);
    printf("standing with flicker: %d of 300 draws missing a frame; seeks=%d\n", missed, seeks - seeks0);

    /* Raw speed: how fast can it go? */
    t0 = GetTickCount();
    for (i = 0; i < 600; i++)
    {
        decoder_set_target(d, 5000 + i);
        decoder_wait_frame(d, 5000 + i, 5000);
    }
    printf("unpaced: 600 frames in %lu ms\n", GetTickCount() - t0);
    /* A disk that pauses for 1 s about every 4 s, as seen in a live game
     * while Steam was writing to the same disk. Without reading ahead the
     * 0.8 s of decoded frames kept ahead run out each time. */
    printf("slow disk, not reading ahead: %d of 900 draws missing a frame\n", play_on_slow_disk(d, s, 24000, 900, 1, 0));
    printf("slow disk, reading ahead: %d of 900 draws missing a frame\n", play_on_slow_disk(d, s, 30000, 900, 1, 1));
    printf("slow disk at double speed, reading ahead: %d of 900 draws missing a frame\n",
            play_on_slow_disk(d, s, 36000, 900, 2, 1));
    printf("slow disk in reverse, reading ahead: %d of 600 draws missing a frame\n",
            play_on_slow_disk(d, s, 43000, 600, -1, 1));
    {
        struct orig_stream_stats io;
        orig_stream_get_stats(s, &io);
        printf("file: %d chunks read, %d took over 50 ms, slowest %.0f ms, %d reads had to wait, reading ahead %s\n",
                io.disk_reads, io.slow_disk_reads, io.slowest_disk_read * 1000.0, io.waits, io.readahead ? "on" : "OFF");
    }
    {
        /* Where the decoder's time went over the whole test. */
        struct decoder_times t;
        decoder_get_times(d, &t);
        printf("decoder time: %d frames, %.2f s waiting for file data (%d waits over 50 ms, longest %.0f ms), %.2f s decoding, "
                "%.2f s storing, %.2f s waiting for the lock, %.2f s seeking\n",
                t.decoded, t.read, t.slow_reads, t.longest_read * 1000.0, t.decode, t.store, t.lock, t.seek);
    }
    decoder_close(d);
    orig_stream_close(s);
    return 0;
}
