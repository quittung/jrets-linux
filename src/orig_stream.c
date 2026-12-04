#include "orig_stream.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The original DLL is not matched by hash or fixed addresses. Its decrypting
 * reader is found by what it is (see find_reader below): the class's type
 * information gives the two method tables, and a few instructions in the
 * methods we call confirm that the object layout we build by hand is the one
 * they expect. Any original that passes is usable, whatever its version. */
#define READER_TYPE ".?AVByteStream2@DX11VideoSampler@@"
#define SLOT_SET_POSITION 7     /* IMFByteStream::SetCurrentPosition */
#define SLOT_READ         9     /* IMFByteStream::Read */
#define SLOTS_BYTESTREAM   10    /* slots that must point at code: up to Read */
#define SLOTS_CALLBACK     5    /* IMFAsyncCallback has five methods */

/* The route files are encrypted in independent 256 KiB chunks and the
 * original decrypts each Read as one pass, so a read must start on a chunk
 * boundary and stay inside the chunk. All reads go through this cache.
 *
 * One thread per stream fetches chunks, and it alone calls into the
 * original. It keeps the chunks ahead of the last read position fetched, in
 * the direction of travel, so that a disk that pauses for a second or two
 * (seen 2026-12-04: single reads of 0.9 s while Steam wrote to the same
 * disk) does not hold the decoder up. The route files hold about 4 MB per
 * second of video, so 128 chunks ahead are about 8 s at the recorded speed. */
#define CHUNK (256 * 1024)
#define AHEAD_CHUNKS 128
#define BEHIND_CHUNKS 16
#define CACHE_CHUNKS (AHEAD_CHUNKS + BEHIND_CHUNKS + 16)
#define NO_CHUNK (~0ull)
#define SLOW_READ_MS 50

/* Layout of DX11VideoSampler::ByteStream2 as built inline by the original's
 * movie loader (0x70 bytes). */
struct bytestream2
{
    void **vtbl_bytestream;      /* 0x00 */
    void **vtbl_callback;        /* 0x08 */
    LONG64 refcount;             /* 0x10 */
    WCHAR *path;                 /* 0x18 */
    HANDLE file;                 /* 0x20 */
    LONG64 position;             /* 0x28 */
    LONG64 size;                 /* 0x30 */
    void *attributes;            /* 0x38 */
    CRITICAL_SECTION cs;         /* 0x40 */
    int flag;                    /* 0x68 */
    int pad;
};

typedef HRESULT (WINAPI *fn_setpos)(void *self, ULONGLONG pos);
typedef HRESULT (WINAPI *fn_read)(void *self, BYTE *dst, ULONG size, ULONG *read);

struct orig_stream
{
    struct bytestream2 *obj;
    CRITICAL_SECTION lock;       /* everything below; never held during a disk read */
    CONDITION_VARIABLE work;     /* fetch thread: position, direction or demand changed */
    CONDITION_VARIABLE ready;    /* readers: a chunk arrived or a fetch failed */
    HANDLE thread;
    int running;
    uint64_t size, n_chunks;
    struct { uint64_t index; int len; uint8_t *data; } cache[CACHE_CHUNKS];
    uint64_t pos;                /* chunk of the latest read */
    uint64_t demand;             /* chunk a reader is waiting for, or NO_CHUNK */
    uint64_t failed;             /* chunk the original would not read, or NO_CHUNK */
    int direction;               /* +1 forward, -1 backward */
    int readahead;               /* 0 = fetch only what is asked for */
    int faulted;                 /* the original crashed in a read: never call it again */
    struct orig_stream_stats stats;
    LONGLONG slowest_ticks;
    DWORD test_stall_every, test_stall_ms, test_last_stall;
};

static char last_error[256];
const char *orig_stream_error(void) { return last_error; }

/* ---- finding the reader in the original DLL ------------------------------ */

struct image
{
    BYTE *base;
    DWORD size;
    IMAGE_SECTION_HEADER *sections;
    int n_sections;
};

static int image_init(struct image *img, HMODULE mod)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)mod;
    IMAGE_NT_HEADERS *nt;

    img->base = (BYTE *)mod;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (IMAGE_NT_HEADERS *)(img->base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return 0;
    img->size = nt->OptionalHeader.SizeOfImage;
    img->sections = IMAGE_FIRST_SECTION(nt);
    img->n_sections = nt->FileHeader.NumberOfSections;
    return 1;
}

/* Is [p, p+len) inside a section of the image that is (or is not) code? */
static int in_image(const struct image *img, const void *p, size_t len, int code)
{
    size_t rva = (const BYTE *)p - img->base;
    int i;

    if ((const BYTE *)p < img->base) return 0;
    for (i = 0; i < img->n_sections; i++)
    {
        const IMAGE_SECTION_HEADER *s = &img->sections[i];
        if (rva < s->VirtualAddress || rva + len > (size_t)s->VirtualAddress + s->Misc.VirtualSize) continue;
        if ((size_t)s->VirtualAddress + s->Misc.VirtualSize > img->size) return 0;
        return !(s->Characteristics & IMAGE_SCN_MEM_EXECUTE) == !code;
    }
    return 0;
}

static const BYTE *find_bytes(const BYTE *start, size_t len, const void *what, size_t what_len)
{
    size_t i;
    if (len < what_len) return NULL;
    for (i = 0; i <= len - what_len; i++)
        if (start[i] == *(const BYTE *)what && !memcmp(start + i, what, what_len)) return start + i;
    return NULL;
}

/* The method table of the reader class for the interface at `offset` in the
 * object. The compiler's type information links them: the class name sits in
 * a type descriptor, a locator record names that descriptor and the offset,
 * and the slot just before each method table points at its locator. */
static void **find_method_table(const struct image *img, DWORD offset, int slots)
{
    int i, j;

    for (i = 0; i < img->n_sections; i++)
    {
        const IMAGE_SECTION_HEADER *s = &img->sections[i];
        const BYTE *start = img->base + s->VirtualAddress, *name;
        DWORD descriptor;

        if (s->Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
        if ((size_t)s->VirtualAddress + s->Misc.VirtualSize > img->size) continue;
        if (!(name = find_bytes(start, s->Misc.VirtualSize, READER_TYPE, sizeof(READER_TYPE)))) continue;
        if (name - img->base < 16) continue;
        descriptor = (DWORD)(name - img->base) - 16;    /* two pointers precede the name */

        for (j = 0; j < img->n_sections; j++)
        {
            const IMAGE_SECTION_HEADER *r = &img->sections[j];
            const BYTE *data = img->base + r->VirtualAddress;
            DWORD o, p;

            if (r->Characteristics & IMAGE_SCN_MEM_EXECUTE) continue;
            if ((size_t)r->VirtualAddress + r->Misc.VirtualSize > img->size || r->Misc.VirtualSize < 24) continue;
            for (o = 0; o + 24 <= r->Misc.VirtualSize; o += 4)
            {
                /* locator: signature 1, offset, -, type descriptor, -, own address (all image-relative) */
                const DWORD *loc = (const DWORD *)(data + o);
                const BYTE *locator = data + o;
                if (loc[0] != 1 || loc[1] != offset || loc[3] != descriptor || loc[5] != r->VirtualAddress + o) continue;
                for (p = 0; p + 8 * (1 + slots) <= r->Misc.VirtualSize; p += 8)
                {
                    void **table = (void **)(data + p + 8);
                    int k;
                    if (*(const BYTE **)(data + p) != locator) continue;
                    for (k = 0; k < slots && in_image(img, table[k], 16, 1); k++) ;
                    if (k == slots) return table;
                }
            }
        }
    }
    return NULL;
}

/* Does the code at `fn` contain these bytes within its first `window` bytes? */
static const BYTE *code_has(const struct image *img, const void *fn, size_t window, const char *bytes, size_t n)
{
    if (!in_image(img, fn, window, 1)) return NULL;
    return find_bytes(fn, window, bytes, n);
}

/* Finds the reader's two method tables and checks the object layout against
 * the instructions that use it. Returns NULL and sets `why` if this is not an
 * original we can drive. */
static int find_reader(HMODULE mod, void ***bytestream, void ***callback, const char **why)
{
    struct image img;
    const BYTE *read, *call, *helper;

    *why = "it is not a 64-bit Windows DLL";
    if (!image_init(&img, mod)) return 0;
    *why = "its decrypting reader was not found";
    if (!(*bytestream = find_method_table(&img, 0, SLOTS_BYTESTREAM))
            || !(*callback = find_method_table(&img, 8, SLOTS_CALLBACK))) return 0;

    *why = "its decrypting reader works differently from the one the mod knows";
    /* SetCurrentPosition compares the new position with the size at +0x30. */
    if (!code_has(&img, (*bytestream)[SLOT_SET_POSITION], 16, "\x48\x3b\x51\x30", 4)) return 0;
    /* Read passes the position at +0x28 on to a helper... */
    read = (*bytestream)[SLOT_READ];
    if (!(call = code_has(&img, read, 48, "\x48\x8b\x41\x28", 4))) return 0;
    if (!(call = find_bytes(call, 43 - (call - read), "\xe8", 1))) return 0;
    helper = call + 5 + *(const LONG *)(call + 1);
    /* ...which uses the file handle at +0x20, the decrypt flag at +0x68 and the lock at +0x40. */
    if (!code_has(&img, helper, 128, "\x48\x8b\x41\x20", 4)
            || !code_has(&img, helper, 128, "\x83\x79\x68\x00", 4)
            || !code_has(&img, helper, 128, "\x48\x8d\x59\x40", 4)) return 0;
    *why = NULL;
    return 1;
}

/* ---- calling into the original without taking the game down --------------- */

/* If the original faults while we are inside one of its methods, execution
 * is put back to where the guard was armed and the call counts as failed.
 * One guarded call at a time (only a stream's fetch thread calls the
 * original, and the game has one route open at a time). */
static struct
{
    CONTEXT at_arm;
    volatile LONG armed, tripped;
    DWORD thread, code;
    void *handler;
} guard;

static LONG CALLBACK guard_handler(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord, *a = &guard.at_arm;

    if (!guard.armed || GetCurrentThreadId() != guard.thread) return EXCEPTION_CONTINUE_SEARCH;
    switch (e->ExceptionRecord->ExceptionCode)
    {
    case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_IN_PAGE_ERROR: case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        break;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
    guard.armed = 0;
    guard.tripped = 1;
    guard.code = e->ExceptionRecord->ExceptionCode;
    c->Rip = a->Rip; c->Rsp = a->Rsp; c->Rbp = a->Rbp; c->EFlags = a->EFlags;
    c->Rax = a->Rax; c->Rbx = a->Rbx; c->Rcx = a->Rcx; c->Rdx = a->Rdx; c->Rsi = a->Rsi; c->Rdi = a->Rdi;
    c->R8 = a->R8; c->R9 = a->R9; c->R10 = a->R10; c->R11 = a->R11;
    c->R12 = a->R12; c->R13 = a->R13; c->R14 = a->R14; c->R15 = a->R15;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* Position the original's reader and read `want` bytes. Returns 0, -1 if the
 * original reported an error, -2 if it faulted. */
static __attribute__((noinline)) int guarded_read(struct bytestream2 *obj, uint64_t off, uint8_t *dst, ULONG want, ULONG *got)
{
    volatile int result = -1;

    if (!guard.handler) guard.handler = AddVectoredExceptionHandler(1, guard_handler);
    guard.thread = GetCurrentThreadId();
    guard.tripped = 0;
    RtlCaptureContext(&guard.at_arm);
    /* A fault below comes back to this point with `tripped` set. */
    if (guard.tripped) return -2;
    guard.armed = 1;
    if (SUCCEEDED(((fn_setpos)obj->vtbl_bytestream[SLOT_SET_POSITION])(obj, off))
            && SUCCEEDED(((fn_read)obj->vtbl_bytestream[SLOT_READ])(obj, dst, want, got)))
        result = 0;
    guard.armed = 0;
    return result;
}

/* ---- the stream ----------------------------------------------------------- */

/* All of these are called with the lock held. */

static int find_chunk(struct orig_stream *s, uint64_t index)
{
    int i;
    for (i = 0; i < CACHE_CHUNKS; i++) if (s->cache[i].index == index) return i;
    return -1;
}

/* The chunks worth keeping around position `pos`: far in the direction of
 * travel, a little the other way. */
static void window(struct orig_stream *s, uint64_t *lo, uint64_t *hi)
{
    uint64_t back = s->direction >= 0 ? BEHIND_CHUNKS : AHEAD_CHUNKS;
    uint64_t fwd = s->direction >= 0 ? AHEAD_CHUNKS : BEHIND_CHUNKS;
    *lo = s->pos > back ? s->pos - back : 0;
    *hi = s->pos + fwd < s->n_chunks ? s->pos + fwd : s->n_chunks - 1;
}

/* The chunk to fetch next: one a reader is waiting for, else the missing one
 * nearest to the position, looking first in the direction of travel.
 * NO_CHUNK if there is nothing to do. */
static uint64_t next_wanted(struct orig_stream *s)
{
    uint64_t lo, hi, i;

    if (s->demand != NO_CHUNK)
    {
        if (find_chunk(s, s->demand) < 0) return s->demand;
        s->demand = NO_CHUNK;
    }
    if (!s->readahead || !s->n_chunks) return NO_CHUNK;
    window(s, &lo, &hi);
    if (s->direction >= 0)
    {
        for (i = s->pos; i <= hi; i++) if (find_chunk(s, i) < 0) return i;
        for (i = s->pos; i-- > lo; ) if (find_chunk(s, i) < 0) return i;
    }
    else
    {
        for (i = s->pos + 1; i-- > lo; ) if (find_chunk(s, i) < 0) return i;
        for (i = s->pos + 1; i <= hi; i++) if (find_chunk(s, i) < 0) return i;
    }
    return NO_CHUNK;
}

/* The slot to put a new chunk in: an empty one, else the one holding the
 * chunk furthest from the position, those outside the window first. The cache
 * is larger than the window, so a chunk inside it is given up only when the
 * position has just moved. */
static int pick_slot(struct orig_stream *s)
{
    uint64_t lo, hi, best_score = 0;
    int i, best = 0;

    window(s, &lo, &hi);
    for (i = 0; i < CACHE_CHUNKS; i++)
    {
        uint64_t index = s->cache[i].index, score;
        if (index == NO_CHUNK) return i;
        score = index > s->pos ? index - s->pos : s->pos - index;
        if (index < lo || index > hi) score += 1ull << 40;
        if (score >= best_score) { best_score = score; best = i; }
    }
    return best;
}

static DWORD WINAPI fetch_thread(void *arg)
{
    struct orig_stream *s = arg;
    LARGE_INTEGER freq, t0, t1;

    QueryPerformanceFrequency(&freq);
    EnterCriticalSection(&s->lock);
    while (s->running)
    {
        uint64_t index = s->faulted ? NO_CHUNK : next_wanted(s), off;
        ULONG got = 0, want;
        uint8_t *data;
        int slot, ret;
        DWORD stall;

        if (index == NO_CHUNK)
        {
            SleepConditionVariableCS(&s->work, &s->lock, 200);
            continue;
        }
        slot = pick_slot(s);
        if (!s->cache[slot].data) s->cache[slot].data = malloc(CHUNK);
        data = s->cache[slot].data;
        /* Nobody reads the slot while it is being filled: it holds no chunk. */
        s->cache[slot].index = NO_CHUNK;
        off = index * CHUNK;
        want = (ULONG)(s->size - off < CHUNK ? s->size - off : CHUNK);
        stall = s->test_stall_ms && GetTickCount() - s->test_last_stall >= s->test_stall_every ? s->test_stall_ms : 0;
        LeaveCriticalSection(&s->lock);
        QueryPerformanceCounter(&t0);
        if (stall) Sleep(stall);
        ret = data ? guarded_read(s->obj, off, data, want, &got) : -1;
        QueryPerformanceCounter(&t1);
        EnterCriticalSection(&s->lock);

        if (stall) s->test_last_stall = GetTickCount();
        s->stats.disk_reads++;
        if (t1.QuadPart - t0.QuadPart > s->slowest_ticks) s->slowest_ticks = t1.QuadPart - t0.QuadPart;
        if ((t1.QuadPart - t0.QuadPart) * 1000 > SLOW_READ_MS * freq.QuadPart) s->stats.slow_disk_reads++;
        if (ret < 0)
        {
            if (ret == -2)
            {
                /* Whatever locks the original held are lost; it is not safe to enter again. */
                s->faulted = 1;
                snprintf(last_error, sizeof(last_error),
                        "the original DLL crashed while reading the movie (exception %#lx at offset %llu)",
                        guard.code, (unsigned long long)off);
            }
            else snprintf(last_error, sizeof(last_error), "the original DLL failed to read the movie at offset %llu",
                    (unsigned long long)off);
            if (s->demand == index)
            {
                s->failed = index;
                s->demand = NO_CHUNK;
            }
            /* A chunk nobody asked for could not be read: stop reading ahead,
             * and let the read that really needs it try again and report. */
            else s->readahead = 0;
        }
        else
        {
            s->cache[slot].index = index;
            s->cache[slot].len = got;
            if (s->demand == index) s->demand = NO_CHUNK;
        }
        WakeAllConditionVariable(&s->ready);
    }
    LeaveCriticalSection(&s->lock);
    return 0;
}

struct orig_stream *orig_stream_open(const WCHAR *orig_dll, const WCHAR *movie_path, int flag)
{
    struct orig_stream *s;
    struct bytestream2 *o;
    void **vtbl_bytestream, **vtbl_callback;
    const char *why;
    LARGE_INTEGER size;
    HANDLE file;
    HMODULE mod;
    size_t len;
    int i;

    _Static_assert(sizeof(struct bytestream2) == 0x70, "ByteStream2 layout");
    _Static_assert(offsetof(struct bytestream2, flag) == 0x68, "ByteStream2 flag offset");

    if (!(mod = LoadLibraryW(orig_dll)))
    {
        DWORD error = GetLastError();
        if (error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND)
            snprintf(last_error, sizeof(last_error), "the game's own DLL is not there as TrainSimMovieMF_orig.dll; "
                    "run the mod's install script again");
        else snprintf(last_error, sizeof(last_error), "the game's own DLL (TrainSimMovieMF_orig.dll) cannot be loaded (error %lu)", error);
        return NULL;
    }
    /* `mod` stays loaded on success: the leaked object below points into it. */
    if (!find_reader(mod, &vtbl_bytestream, &vtbl_callback, &why))
    {
        snprintf(last_error, sizeof(last_error),
                "the original DLL cannot be used: %s (this game version needs a newer mod)", why);
        FreeLibrary(mod);
        return NULL;
    }
    file = CreateFileW(movie_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size))
    {
        snprintf(last_error, sizeof(last_error), "cannot open movie file (error %lu)", GetLastError());
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        FreeLibrary(mod);
        return NULL;
    }

    s = calloc(1, sizeof(*s));
    /* Allocated by us and never released to zero: the original would free it
     * with its own C runtime's heap. */
    o = calloc(1, sizeof(*o));
    len = lstrlenW(movie_path) + 1;
    if (!s || !o || !(o->path = calloc(len, sizeof(WCHAR))))
    {
        snprintf(last_error, sizeof(last_error), "out of memory");
        free(s);
        free(o);
        CloseHandle(file);
        FreeLibrary(mod);
        return NULL;
    }
    o->vtbl_bytestream = vtbl_bytestream;
    o->vtbl_callback = vtbl_callback;
    o->refcount = 2;
    memcpy(o->path, movie_path, len * sizeof(WCHAR));
    InitializeCriticalSection(&o->cs);
    o->flag = flag;
    o->file = file;
    o->size = size.QuadPart;

    s->obj = o;
    s->size = size.QuadPart;
    s->n_chunks = (s->size + CHUNK - 1) / CHUNK;
    InitializeCriticalSection(&s->lock);
    InitializeConditionVariable(&s->work);
    InitializeConditionVariable(&s->ready);
    for (i = 0; i < CACHE_CHUNKS; i++) s->cache[i].index = NO_CHUNK;
    s->demand = s->failed = NO_CHUNK;
    s->direction = 1;
    s->readahead = 1;
    s->stats.readahead = 1;
    s->running = 1;
    last_error[0] = 0;
    if (!(s->thread = CreateThread(NULL, 0, fetch_thread, s, 0, NULL)))
    {
        snprintf(last_error, sizeof(last_error), "cannot start the thread that reads the movie (error %lu)", GetLastError());
        DeleteCriticalSection(&s->lock);
        CloseHandle(file);
        free(s);
        return NULL;    /* o and mod stay, as after a successful open */
    }
    return s;
}

uint64_t orig_stream_size(struct orig_stream *s) { return s->size; }

int orig_stream_read(struct orig_stream *s, uint64_t offset, uint8_t *dst, int size)
{
    int done = 0;

    if (offset >= s->size) return 0;
    if (offset + size > s->size) size = (int)(s->size - offset);
    EnterCriticalSection(&s->lock);
    while (done < size)
    {
        uint64_t pos = offset + done, index = pos / CHUNK;
        int in_chunk = (int)(pos % CHUNK), slot, n, waited = 0;

        if (s->pos != index)
        {
            s->pos = index;
            WakeAllConditionVariable(&s->work);
        }
        while ((slot = find_chunk(s, index)) < 0)
        {
            if (s->faulted || !s->running) break;
            if (s->failed == index) { s->failed = NO_CHUNK; break; }
            if (!waited++) s->stats.waits++;
            s->demand = index;
            WakeAllConditionVariable(&s->work);
            SleepConditionVariableCS(&s->ready, &s->lock, 100);
        }
        if (slot < 0) { done = done ? done : -1; break; }
        n = s->cache[slot].len - in_chunk;
        if (n <= 0) break;
        if (n > size - done) n = size - done;
        memcpy(dst + done, s->cache[slot].data + in_chunk, n);
        done += n;
    }
    LeaveCriticalSection(&s->lock);
    return done;
}

void orig_stream_set_direction(struct orig_stream *s, int direction)
{
    direction = direction < 0 ? -1 : 1;
    EnterCriticalSection(&s->lock);
    if (s->direction != direction)
    {
        s->direction = direction;
        WakeAllConditionVariable(&s->work);
    }
    LeaveCriticalSection(&s->lock);
}

void orig_stream_get_stats(struct orig_stream *s, struct orig_stream_stats *stats)
{
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    EnterCriticalSection(&s->lock);
    *stats = s->stats;
    stats->slowest_disk_read = (double)s->slowest_ticks / (double)freq.QuadPart;
    stats->readahead = s->readahead;
    LeaveCriticalSection(&s->lock);
}

int orig_stream_faulted(struct orig_stream *s) { return s->faulted; }

void orig_stream_test_break(struct orig_stream *s) { s->obj->vtbl_bytestream = (void **)8; }

void orig_stream_test_stall(struct orig_stream *s, int every_ms, int stall_ms)
{
    EnterCriticalSection(&s->lock);
    s->test_stall_every = every_ms;
    s->test_stall_ms = stall_ms;
    s->test_last_stall = GetTickCount();
    LeaveCriticalSection(&s->lock);
}

void orig_stream_test_readahead(struct orig_stream *s, int on)
{
    EnterCriticalSection(&s->lock);
    s->readahead = on;
    WakeAllConditionVariable(&s->work);
    LeaveCriticalSection(&s->lock);
}

void orig_stream_close(struct orig_stream *s)
{
    int i;
    if (!s) return;
    EnterCriticalSection(&s->lock);
    s->running = 0;
    WakeAllConditionVariable(&s->work);
    WakeAllConditionVariable(&s->ready);
    LeaveCriticalSection(&s->lock);
    WaitForSingleObject(s->thread, INFINITE);
    CloseHandle(s->thread);
    CloseHandle(s->obj->file);
    s->obj->file = NULL;
    for (i = 0; i < CACHE_CHUNKS; i++) free(s->cache[i].data);
    DeleteCriticalSection(&s->lock);
    free(s);   /* s->obj is intentionally leaked, see orig_stream_open */
}
