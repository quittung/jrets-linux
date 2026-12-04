#include "decoder.h"
#include <windows.h>
#include <stdio.h>
#include <limits.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>

/* The window of frames kept ready around the game's position follows the
 * direction of travel: far ahead in that direction, a little the other way.
 * After a seek everything from the keyframe on is kept as well (up to one
 * keyframe gap below the window), so the ring must hold the window plus the
 * longest keyframe gap, or a seek backwards overwrites the frames on screen.
 * Keyframe gaps differ between route files (30 and 59 frames seen), so the
 * ring is sized per file. At 3.1 MB per 1080p frame, 96 frames are about
 * 300 MB; slots are allocated when first used. */
#define WINDOW_LEAD 48
#define WINDOW_TRAIL 8
#define RING_MIN 96
#define RING_SPARE 8
#define RING_MAX 224
/* A needed frame this far past the decoder's position is reached faster by
 * seeking than by decoding everything in between. */
#define SEEK_IF_AHEAD 90
/* The direction of travel turns only once the position has gone this many
 * frames back from the furthest point reached (or forward from the lowest).
 * At a standstill the game's position can step back a frame and forward
 * again; turning the window round each time throws away frames and seeks.
 * Less than WINDOW_TRAIL, so the frames passed meanwhile are still kept. */
#define TURN_AFTER 4
#define IO_BUFFER (256 * 1024)
/* A read of the route file that takes this long is counted as slow; a normal
 * one takes well under a millisecond. */
#define SLOW_READ_MS 50

struct slot { int frame; uint8_t *data; };

struct decoder
{
    struct orig_stream *stream;
    uint64_t io_pos;
    AVFormatContext *fmt;
    AVCodecContext *codec;
    AVIOContext *io;
    int video_index;
    AVRational time_base, frame_rate;
    int64_t start_pts;
    struct decoder_info info;
    int frame_bytes;

    CRITICAL_SECTION cs;
    CONDITION_VARIABLE wake;      /* decoder thread: target moved / room freed */
    CONDITION_VARIABLE produced;  /* waiters: a frame was added */
    HANDLE thread;
    int running;
    int target;
    int direction;                /* +1 forward, -1 backward, see TURN_AFTER */
    int turn_mark;                /* furthest frame reached in the current direction */
    int next_out;                 /* frame number the decoder will produce next, -1 = must seek */
    struct slot *ring;
    int ring_size;
    int n_decoded, n_seeks, n_damaged;
    LONGLONG busy_ticks;          /* time spent reading, decoding and storing frames */
    /* Where the decoder thread's time went, for the stall report. Each tick
     * is counted once; reads are taken out of the call they happened in. */
    LONGLONG read_ticks, decode_ticks, store_ticks, lock_ticks, seek_ticks, longest_read_ticks;
    int n_slow_reads;
    int damaged[20];              /* first damaged frame numbers */
};

static char last_error[256];
const char *decoder_error(void) { return last_error; }

static LONGLONG ticks(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static LONGLONG ticks_per_second(void)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
}

/* Only the thread that is decoding calls this (the opener, then the decoder
 * thread), so the counters need no lock to write. */
static int io_read(void *opaque, uint8_t *buf, int size)
{
    struct decoder *d = opaque;
    LONGLONG t0 = ticks(), dt;
    int n;

    /* Reading ahead in the file follows the direction of travel. Read without
     * the lock: a stale value only delays the turn by one read. */
    orig_stream_set_direction(d->stream, d->direction);
    n = orig_stream_read(d->stream, d->io_pos, buf, size);

    dt = ticks() - t0;
    d->read_ticks += dt;
    if (dt > d->longest_read_ticks) d->longest_read_ticks = dt;
    if (dt * 1000 > SLOW_READ_MS * ticks_per_second()) d->n_slow_reads++;
    if (n < 0) return AVERROR(EIO);
    if (n == 0) return AVERROR_EOF;
    d->io_pos += n;
    return n;
}

static int64_t io_seek(void *opaque, int64_t offset, int whence)
{
    struct decoder *d = opaque;
    if (whence == AVSEEK_SIZE) return (int64_t)orig_stream_size(d->stream);
    whence &= ~AVSEEK_FORCE;
    if (whence == SEEK_SET) d->io_pos = offset;
    else if (whence == SEEK_CUR) d->io_pos += offset;
    else if (whence == SEEK_END) d->io_pos = orig_stream_size(d->stream) + offset;
    else return AVERROR(EINVAL);
    return (int64_t)d->io_pos;
}

static int pts_to_frame(struct decoder *d, int64_t pts)
{
    return (int)av_rescale_q_rnd(pts - d->start_pts, d->time_base, av_inv_q(d->frame_rate), AV_ROUND_NEAR_INF);
}

static int64_t frame_to_pts(struct decoder *d, int frame)
{
    return d->start_pts + av_rescale_q(frame, av_inv_q(d->frame_rate), d->time_base);
}

static struct slot *find_slot(struct decoder *d, int frame)
{
    struct slot *s = &d->ring[(unsigned)frame % (unsigned)d->ring_size];
    return s->frame == frame ? s : NULL;
}

/* Pack a decoded 4:2:0 picture into tight NV12. */
static void store_frame(struct decoder *d, const AVFrame *f, int number)
{
    struct slot *s = &d->ring[(unsigned)number % (unsigned)d->ring_size];
    int w = d->info.width, h = d->info.height, x, y;
    uint8_t *dst;

    if (!s->data) s->data = av_malloc(d->frame_bytes);
    dst = s->data;
    s->frame = -1;
    for (y = 0; y < h; y++)
        memcpy(dst + y * w, f->data[0] + y * f->linesize[0], w);
    dst += w * h;
    if (f->format == AV_PIX_FMT_NV12)
        for (y = 0; y < h / 2; y++)
            memcpy(dst + y * w, f->data[1] + y * f->linesize[1], w);
    else
        for (y = 0; y < h / 2; y++)
        {
            const uint8_t *u = f->data[1] + y * f->linesize[1], *v = f->data[2] + y * f->linesize[2];
            uint8_t *o = dst + y * w;
            for (x = 0; x < w / 2; x++) { o[2 * x] = u[x]; o[2 * x + 1] = v[x]; }
        }
    s->frame = number;
}

/* The frame the decoder should produce next: the missing frame nearest to
 * the game's position, looking first in the direction of travel. -1 if the
 * whole window is ready. Called with the lock held. */
static int next_needed(struct decoder *d)
{
    int last = d->info.total_frames > 0 ? d->info.total_frames - 1 : INT_MAX;
    int fwd = d->direction >= 0, t = d->target, f;
    int lo = t - (fwd ? WINDOW_TRAIL : WINDOW_LEAD), hi = t + (fwd ? WINDOW_LEAD : WINDOW_TRAIL);

    if (lo < 0) lo = 0;
    if (hi > last) hi = last;
    if (fwd)
    {
        for (f = t; f <= hi; f++) if (!find_slot(d, f)) return f;
        for (f = t - 1; f >= lo; f--) if (!find_slot(d, f)) return f;
    }
    else
    {
        for (f = t; f >= lo; f--) if (!find_slot(d, f)) return f;
        for (f = t + 1; f <= hi; f++) if (!find_slot(d, f)) return f;
    }
    return -1;
}

static DWORD WINAPI decode_thread(void *arg)
{
    struct decoder *d = arg;
    AVPacket *pkt = av_packet_alloc();
    LONGLONG t0, t1, t2, r0;
    AVFrame *frame = av_frame_alloc();
    int eof = 0, after_seek = 0;

    EnterCriticalSection(&d->cs);
    while (d->running)
    {
        int need = next_needed(d), ret;

        if (need < 0)
        {
            SleepConditionVariableCS(&d->wake, &d->cs, 100);
            continue;
        }
        /* Decoding forward reaches `need` only if it lies at or shortly after
         * the decoder's position; otherwise reposition. In reverse travel
         * this happens once per GOP: the seek lands on the keyframe at or
         * before `need`, and every frame from there on is kept. */
        /* While a seek is still in flight (no frame out yet, which takes
         * about 50 ms) the decoder's real position is unknown; deciding again
         * now would restart the seek every time the game moves on. */
        if (!after_seek && (d->next_out < 0 || need < d->next_out || need >= d->next_out + SEEK_IF_AHEAD))
        {
            LeaveCriticalSection(&d->cs);
            t0 = ticks(); r0 = d->read_ticks;
            avcodec_flush_buffers(d->codec);
            av_seek_frame(d->fmt, d->video_index, frame_to_pts(d, need), AVSEEK_FLAG_BACKWARD);
            t1 = ticks();
            EnterCriticalSection(&d->cs);
            d->seek_ticks += (t1 - t0) - (d->read_ticks - r0);
            d->lock_ticks += ticks() - t1;
            d->n_seeks++;
            d->next_out = need;         /* corrected by the first decoded frame */
            after_seek = 1;
            eof = 0;
            /* fall through and decode until the first frame comes out */
        }
        else if (eof)
        {
            SleepConditionVariableCS(&d->wake, &d->cs, 100);
            continue;
        }

        LeaveCriticalSection(&d->cs);
        t0 = ticks(); r0 = d->read_ticks;
        ret = avcodec_receive_frame(d->codec, frame);
        if (ret == AVERROR(EAGAIN))
        {
            ret = av_read_frame(d->fmt, pkt);
            if (ret >= 0)
            {
                if (pkt->stream_index == d->video_index) avcodec_send_packet(d->codec, pkt);
                av_packet_unref(pkt);
            }
            else avcodec_send_packet(d->codec, NULL);   /* drain */
            t1 = ticks();
            EnterCriticalSection(&d->cs);
            d->busy_ticks += t1 - t0;
            /* Unpacking the file counts as decoding; the reads inside it do not. */
            d->decode_ticks += (t1 - t0) - (d->read_ticks - r0);
            d->lock_ticks += ticks() - t1;
            continue;
        }
        t1 = ticks();
        EnterCriticalSection(&d->cs);
        t2 = ticks();
        d->decode_ticks += t1 - t0;
        d->lock_ticks += t2 - t1;
        if (ret < 0) { eof = 1; after_seek = 0; continue; }

        {
            int number = pts_to_frame(d, frame->best_effort_timestamp);
            /* Packed under the lock (about 1 ms); readers copy under it too. */
            store_frame(d, frame, number);
            t1 = ticks();
            d->busy_ticks += t1 - t0;
            d->store_ticks += t1 - t2;
            d->n_decoded++;
            /* Damaged input makes the decoder fill the gap from the previous
             * frame; count it so it shows in the log instead of on screen only. */
            if (frame->decode_error_flags || (frame->flags & AV_FRAME_FLAG_CORRUPT))
            {
                d->n_damaged++;
                if (d->n_damaged <= 20) d->damaged[d->n_damaged - 1] = number;
            }
            d->next_out = number + 1;
            after_seek = 0;
            WakeAllConditionVariable(&d->produced);
        }
        av_frame_unref(frame);
    }
    LeaveCriticalSection(&d->cs);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return 0;
}

struct decoder *decoder_open(struct orig_stream *stream)
{
    struct decoder *d = calloc(1, sizeof(*d));
    const AVCodec *codec;
    AVStream *st;
    int i, ret, first_key = -1, second_key = -1, prev_key = -1, longest_gap = 1;

    d->stream = stream;
    d->next_out = -1;
    d->direction = 1;
    d->fmt = avformat_alloc_context();
    d->io = avio_alloc_context(av_malloc(IO_BUFFER), IO_BUFFER, 0, d, io_read, NULL, io_seek);
    d->fmt->pb = d->io;
    if ((ret = avformat_open_input(&d->fmt, NULL, NULL, NULL)) < 0
            || (ret = avformat_find_stream_info(d->fmt, NULL)) < 0)
    {
        snprintf(last_error, sizeof(last_error), "cannot parse movie (%d)", ret);
        return NULL;
    }
    d->video_index = av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (d->video_index < 0 || !codec)
    {
        snprintf(last_error, sizeof(last_error), "no decodable video stream");
        return NULL;
    }
    st = d->fmt->streams[d->video_index];
    d->codec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(d->codec, st->codecpar);
    d->codec->thread_count = 0;
    d->codec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if ((ret = avcodec_open2(d->codec, codec, NULL)) < 0)
    {
        snprintf(last_error, sizeof(last_error), "cannot open H.264 decoder (%d)", ret);
        return NULL;
    }
    d->time_base = st->time_base;
    d->frame_rate = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
    d->start_pts = st->start_time == AV_NOPTS_VALUE ? 0 : st->start_time;
    d->info.width = st->codecpar->width;
    d->info.height = st->codecpar->height;
    d->info.fps = av_q2d(d->frame_rate);
    d->info.total_frames = (int)st->nb_frames;
    d->frame_bytes = d->info.width * d->info.height * 3 / 2;

    /* Keyframe spacing from the sample index: the distance between the first
     * two is what the game is told; the longest one sizes the ring. */
    for (i = 0; i < avformat_index_get_entries_count(st); i++)
    {
        const AVIndexEntry *e = avformat_index_get_entry(st, i);
        int key;
        if (!(e->flags & AVINDEX_KEYFRAME)) continue;
        key = pts_to_frame(d, e->timestamp);
        if (first_key < 0) first_key = key;
        else if (second_key < 0) second_key = key;
        if (prev_key >= 0 && key - prev_key > longest_gap) longest_gap = key - prev_key;
        prev_key = key;
    }
    d->info.keyframe_interval = second_key > first_key ? second_key - first_key : 1;
    d->info.longest_keyframe_gap = longest_gap;
    d->ring_size = WINDOW_LEAD + WINDOW_TRAIL + longest_gap + RING_SPARE;
    if (d->ring_size < RING_MIN) d->ring_size = RING_MIN;
    if (d->ring_size > RING_MAX) d->ring_size = RING_MAX;
    d->info.cache_frames = d->ring_size;
    d->ring = calloc(d->ring_size, sizeof(*d->ring));
    if (!d->ring)
    {
        snprintf(last_error, sizeof(last_error), "out of memory for the frame cache");
        return NULL;
    }
    for (i = 0; i < d->ring_size; i++) d->ring[i].frame = -1;

    InitializeCriticalSection(&d->cs);
    InitializeConditionVariable(&d->wake);
    InitializeConditionVariable(&d->produced);
    d->running = 1;
    d->thread = CreateThread(NULL, 0, decode_thread, d, 0, NULL);
    return d;
}

void decoder_close(struct decoder *d)
{
    int i;
    if (!d) return;
    EnterCriticalSection(&d->cs);
    d->running = 0;
    WakeAllConditionVariable(&d->wake);
    LeaveCriticalSection(&d->cs);
    WaitForSingleObject(d->thread, INFINITE);
    CloseHandle(d->thread);
    avcodec_free_context(&d->codec);
    avformat_close_input(&d->fmt);
    if (d->io) { av_freep(&d->io->buffer); avio_context_free(&d->io); }
    for (i = 0; i < d->ring_size; i++) av_free(d->ring[i].data);
    free(d->ring);
    DeleteCriticalSection(&d->cs);
    free(d);
}

const struct decoder_info *decoder_get_info(struct decoder *d) { return &d->info; }

void decoder_set_target(struct decoder *d, int frame)
{
    EnterCriticalSection(&d->cs);
    if (d->target != frame)
    {
        if (abs(frame - d->target) > WINDOW_LEAD)
        {
            /* A jump, not travel: the game drives on forwards from there. */
            d->direction = 1;
            d->turn_mark = frame;
        }
        else if (d->direction >= 0 ? frame > d->turn_mark : frame < d->turn_mark)
            d->turn_mark = frame;
        else if (d->direction >= 0 ? d->turn_mark - frame >= TURN_AFTER : frame - d->turn_mark >= TURN_AFTER)
        {
            d->direction = -d->direction;
            d->turn_mark = frame;
        }
        d->target = frame;
        WakeAllConditionVariable(&d->wake);
    }
    LeaveCriticalSection(&d->cs);
}

int decoder_copy_frame(struct decoder *d, int frame, uint8_t *dst, int pitch, int uv_offset)
{
    struct slot *s;
    int w = d->info.width, h = d->info.height, y, ok = 0;

    EnterCriticalSection(&d->cs);
    if ((s = find_slot(d, frame)))
    {
        for (y = 0; y < h; y++) memcpy(dst + y * pitch, s->data + y * w, w);
        for (y = 0; y < h / 2; y++) memcpy(dst + uv_offset + y * pitch, s->data + w * h + y * w, w);
        ok = 1;
    }
    LeaveCriticalSection(&d->cs);
    return ok;
}

const uint8_t *decoder_lock_frame(struct decoder *d, int frame)
{
    struct slot *s;
    EnterCriticalSection(&d->cs);
    if ((s = find_slot(d, frame))) return s->data;
    LeaveCriticalSection(&d->cs);
    return NULL;
}

void decoder_unlock_frame(struct decoder *d)
{
    LeaveCriticalSection(&d->cs);
}

int decoder_wait_frame(struct decoder *d, int frame, int timeout_ms)
{
    DWORD end = GetTickCount() + timeout_ms;
    int ok;

    EnterCriticalSection(&d->cs);
    while (!(ok = find_slot(d, frame) != NULL))
    {
        DWORD now = GetTickCount();
        if ((int)(end - now) <= 0) break;
        SleepConditionVariableCS(&d->produced, &d->cs, end - now);
    }
    LeaveCriticalSection(&d->cs);
    return ok;
}

void decoder_stats(struct decoder *d, int *decoded, int *seeks, int *lo, int *hi)
{
    int i, mn = -1, mx = -1;
    EnterCriticalSection(&d->cs);
    for (i = 0; i < d->ring_size; i++)
    {
        int f = d->ring[i].frame;
        if (f < 0) continue;
        if (mn < 0 || f < mn) mn = f;
        if (f > mx) mx = f;
    }
    *decoded = d->n_decoded; *seeks = d->n_seeks; *lo = mn; *hi = mx;
    LeaveCriticalSection(&d->cs);
}

double decoder_busy_seconds(struct decoder *d)
{
    double seconds;
    EnterCriticalSection(&d->cs);
    seconds = (double)d->busy_ticks / (double)ticks_per_second();
    LeaveCriticalSection(&d->cs);
    return seconds;
}

void decoder_get_times(struct decoder *d, struct decoder_times *t)
{
    double per_tick = 1.0 / (double)ticks_per_second();
    EnterCriticalSection(&d->cs);
    t->read = d->read_ticks * per_tick;
    t->decode = d->decode_ticks * per_tick;
    t->store = d->store_ticks * per_tick;
    t->lock = d->lock_ticks * per_tick;
    t->seek = d->seek_ticks * per_tick;
    t->longest_read = d->longest_read_ticks * per_tick;
    t->slow_reads = d->n_slow_reads;
    t->decoded = d->n_decoded;
    LeaveCriticalSection(&d->cs);
}

int decoder_damaged(struct decoder *d, int *frames, int max)
{
    int i, n;
    EnterCriticalSection(&d->cs);
    n = d->n_damaged;
    for (i = 0; i < n && i < max && i < 20; i++) frames[i] = d->damaged[i];
    LeaveCriticalSection(&d->cs);
    return n;
}
