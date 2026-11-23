/* Dump frames exactly as the replacement DLL hands them to the game (tight
 * NV12), for visual inspection.
 * Usage: dump_frames.exe <original dll> <movie> <out dir> <first> <step> <count> */
#include "../decoder.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, WCHAR **argv)
{
    struct orig_stream *s;
    struct decoder *d;
    const struct decoder_info *in;
    int first, step, count, i;
    uint8_t *buf;

    if (argc < 7) { printf("usage: dump_frames <orig dll> <movie> <out dir> <first> <step> <count>\n"); return 2; }
    first = _wtoi(argv[4]); step = _wtoi(argv[5]); count = _wtoi(argv[6]);
    if (!(s = orig_stream_open(argv[1], argv[2], 1))) { printf("stream: %s\n", orig_stream_error()); return 1; }
    if (!(d = decoder_open(s))) { printf("decoder: %s\n", decoder_error()); return 1; }
    in = decoder_get_info(d);
    buf = malloc(in->width * in->height * 3 / 2);
    for (i = 0; i < count; i++)
    {
        int f = first + i * step;
        WCHAR path[MAX_PATH];
        DWORD written;
        HANDLE h;

        decoder_set_target(d, f);
        if (!decoder_wait_frame(d, f, 10000) || !decoder_copy_frame(d, f, buf, in->width, in->width * in->height))
        {
            printf("frame %d missing\n", f);
            continue;
        }
        swprintf(path, MAX_PATH, L"%ls\\frame_%05d.nv12", argv[3], f);
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        WriteFile(h, buf, in->width * in->height * 3 / 2, &written, NULL);
        CloseHandle(h);
    }
    printf("dumped %d frames from %d step %d\n", count, first, step);
    decoder_close(d);
    orig_stream_close(s);
    return 0;
}
