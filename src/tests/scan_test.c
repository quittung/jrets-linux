/* Decode a stretch of the movie in order and report decoder errors.
 * Usage: scan_test.exe <original dll> <movie> <first frame> <count> */
#include "../decoder.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <libavutil/log.h>

static int n_messages;
static void log_cb(void *avcl, int level, const char *fmt, va_list ap)
{
    char line[512];
    if (level > AV_LOG_WARNING) return;
    vsnprintf(line, sizeof(line), fmt, ap);
    if (n_messages++ < 25) printf("  ffmpeg[%d]: %s", level, line);
}

int wmain(int argc, WCHAR **argv)
{
    struct orig_stream *s;
    struct decoder *d;
    int first, count, i, missing = 0, frames[20], n;

    if (argc < 5) { printf("usage: scan_test <orig dll> <movie> <first> <count>\n"); return 2; }
    first = _wtoi(argv[3]); count = _wtoi(argv[4]);
    av_log_set_callback(log_cb);
    if (!(s = orig_stream_open(argv[1], argv[2], 1))) { printf("stream: %s\n", orig_stream_error()); return 1; }
    if (!(d = decoder_open(s))) { printf("decoder: %s\n", decoder_error()); return 1; }
    for (i = 0; i < count; i++)
    {
        decoder_set_target(d, first + i);
        if (!decoder_wait_frame(d, first + i, 5000)) missing++;
    }
    n = decoder_damaged(d, frames, 20);
    printf("frames %d..%d: %d not produced, %d flagged damaged, %d decoder messages\n",
            first, first + count - 1, missing, n, n_messages);
    for (i = 0; i < n && i < 20; i++) printf("  damaged frame %d\n", frames[i]);
    decoder_close(d);
    orig_stream_close(s);
    return 0;
}
