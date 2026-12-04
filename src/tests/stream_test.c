/* Offline check: borrow the original's decryption and look at the MP4 header.
 * Usage: stream_test.exe <original dll> <movie file> [flag] [break]
 * With "break", also checks that a crash inside the original is survived. */
#include "../orig_stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int wmain(int argc, WCHAR **argv)
{
    struct orig_stream *s;
    uint8_t head[16], mid[8];
    int n;

    if (argc < 3) { printf("usage: stream_test <orig dll> <movie> [flag]\n"); return 2; }
    s = orig_stream_open(argv[1], argv[2], argc > 3 ? _wtoi(argv[3]) : 0);
    if (!s) { printf("open failed: %s\n", orig_stream_error()); return 1; }
    printf("size=%llu\n", (unsigned long long)orig_stream_size(s));
    n = orig_stream_read(s, 0, head, sizeof(head));
    printf("read=%d box=%c%c%c%c brand=%c%c%c%c\n", n, head[4], head[5], head[6], head[7],
            head[8], head[9], head[10], head[11]);
    /* a read that straddles a chunk boundary must also work */
    n = orig_stream_read(s, 256 * 1024 - 4, mid, sizeof(mid));
    printf("straddle read=%d\n", n);
    printf(memcmp(head + 4, "ftyp", 4) ? "FAIL: no ftyp box\n" : "OK: decrypted MP4 header\n");
    if (argc > 4 && !wcscmp(argv[4], L"break"))
    {
        /* Far from anything read so far, so not already read ahead. Wait for
         * the reading ahead at the start of the file to finish first, or
         * the crash would hit a chunk nobody is waiting for. */
        uint64_t away = orig_stream_size(s) / 2 / (256 * 1024) * (256 * 1024);
        Sleep(1500);
        orig_stream_test_break(s);
        n = orig_stream_read(s, away, mid, sizeof(mid));
        printf("after a forced crash: read=%d faulted=%d: %s\n", n, orig_stream_faulted(s), orig_stream_error());
        n = orig_stream_read(s, away + 400 * 256 * 1024, mid, sizeof(mid));
        printf(n == -1 && orig_stream_faulted(s) ? "OK: crash survived, later reads refused\n" : "FAIL: crash guard\n");
    }
    orig_stream_close(s);
    return 0;
}
