/* Frame server: decodes a route movie on a background thread and keeps a
 * window of frames around the position the game is at, as NV12 in memory. */
#ifndef DECODER_H
#define DECODER_H
#include <stdint.h>
#include "orig_stream.h"

struct decoder;

struct decoder_info
{
    int width, height;
    int total_frames;
    int keyframe_interval;      /* first gap, as the game is told */
    int longest_keyframe_gap;
    int cache_frames;           /* frames the cache holds, sized from the longest gap */
    double fps;
};

struct decoder *decoder_open(struct orig_stream *stream);
void decoder_close(struct decoder *d);
const struct decoder_info *decoder_get_info(struct decoder *d);
const char *decoder_error(void);

/* Tell the decoder which frame the game is showing. Never blocks. */
void decoder_set_target(struct decoder *d, int frame);
/* Copy frame `frame` as NV12 (Y plane then interleaved UV, each row `pitch`
 * bytes apart) into dst. Returns 1 if the frame was available, else 0. */
int decoder_copy_frame(struct decoder *d, int frame, uint8_t *dst, int pitch, int uv_offset);
/* Direct access to a cached frame as tight NV12 (width bytes per row, Y then
 * UV). Returns NULL if not available. While a non-NULL pointer is held the
 * decoder is paused; call decoder_unlock_frame promptly. */
const uint8_t *decoder_lock_frame(struct decoder *d, int frame);
void decoder_unlock_frame(struct decoder *d);

/* Block until `frame` is decoded or timeout_ms passes. Returns 1 if ready. */
int decoder_wait_frame(struct decoder *d, int frame, int timeout_ms);
/* Counters for logging. */
void decoder_stats(struct decoder *d, int *decoded, int *seeks, int *cached_lo, int *cached_hi);

/* Time the decoder thread spent reading, decoding and storing frames. */
double decoder_busy_seconds(struct decoder *d);

/* Where the decoder thread's time has gone since the route was opened, in
 * seconds; each moment is counted under one heading only. Time under none of
 * them was spent idle, with the window of frames full. */
struct decoder_times
{
    double read;            /* waiting for the route file (through the game's own DLL) */
    double decode;          /* unpacking and decoding */
    double store;           /* copying decoded frames into the cache */
    double lock;            /* waiting while the game copied a frame out */
    double seek;            /* repositioning, without the reads it caused */
    double longest_read;    /* the slowest single read */
    int slow_reads;         /* reads that took over 50 ms */
    int decoded;            /* frames decoded */
};
void decoder_get_times(struct decoder *d, struct decoder_times *t);

/* Number of frames the decoder flagged as damaged; first few frame numbers. */
int decoder_damaged(struct decoder *d, int *frames, int max);

#endif
