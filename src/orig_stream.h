/* Decrypted access to a route movie, using the original TrainSimMovieMF.dll's
 * own decrypting byte stream. We never read or hold the key: we build the
 * object the original would build and call its Read through its method table.
 * The original is recognised by its reader class, not by hash or version, and
 * a crash inside it is turned into a failed read. */
#ifndef ORIG_STREAM_H
#define ORIG_STREAM_H
#include <windows.h>
#include <stdint.h>

struct orig_stream;

/* orig_dll: file name or path of the original DLL (renamed copy). Returns
 * NULL, with the reason in orig_stream_error(), if the file is missing or its
 * reader is not one we know how to drive. */
struct orig_stream *orig_stream_open(const WCHAR *orig_dll, const WCHAR *movie_path, int flag);
uint64_t orig_stream_size(struct orig_stream *s);
/* Read decrypted bytes at any offset/size. Returns bytes read, or -1. The
 * file is read ahead of the latest read position on a thread of the stream's
 * own, so in steady travel this copies from memory and does not wait for the
 * disk. */
int orig_stream_read(struct orig_stream *s, uint64_t offset, uint8_t *dst, int size);
/* Which way the reads are moving through the file: +1 towards the end, -1
 * towards the start. Reading ahead follows it. */
void orig_stream_set_direction(struct orig_stream *s, int direction);

struct orig_stream_stats
{
    int disk_reads;             /* chunks read from the file */
    int slow_disk_reads;        /* of those, the ones that took over 50 ms */
    double slowest_disk_read;   /* seconds */
    int waits;                  /* reads that had to wait for the disk */
    int readahead;              /* 0 if reading ahead has been switched off */
};
void orig_stream_get_stats(struct orig_stream *s, struct orig_stream_stats *stats);
void orig_stream_close(struct orig_stream *s);
const char *orig_stream_error(void);
/* True once the original has crashed inside a read; all later reads fail and
 * orig_stream_error() says what happened. */
int orig_stream_faulted(struct orig_stream *s);
/* For tests: make the next read fault inside the guarded call. */
void orig_stream_test_break(struct orig_stream *s);
/* For tests: a disk that pauses for stall_ms about every every_ms; 0 = off. */
void orig_stream_test_stall(struct orig_stream *s, int every_ms, int stall_ms);
/* For tests: switch reading ahead off or on. */
void orig_stream_test_readahead(struct orig_stream *s, int on);

#endif
