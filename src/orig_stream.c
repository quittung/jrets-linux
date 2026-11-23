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
 * boundary and stay inside the chunk. All reads go through this cache. */
#define CHUNK (256 * 1024)
#define CACHE_CHUNKS 16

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
    CRITICAL_SECTION lock;
    uint64_t size;
    struct { uint64_t index; int len; uint32_t stamp; uint8_t *data; } cache[CACHE_CHUNKS];
    uint32_t clock;
    int faulted;                 /* the original crashed in a read: never call it again */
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
 * One guarded call at a time (reads are serialised per stream, and the game
 * has one route open at a time). */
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
    InitializeCriticalSection(&s->lock);
    for (i = 0; i < CACHE_CHUNKS; i++) s->cache[i].index = ~0ull;
    last_error[0] = 0;
    return s;
}

uint64_t orig_stream_size(struct orig_stream *s) { return s->size; }

/* Returns the cache slot holding chunk `index`, fetching it if needed. */
static int load_chunk(struct orig_stream *s, uint64_t index)
{
    int i, victim = 0, ret;
    ULONG got = 0, want;
    uint64_t off = index * CHUNK;

    if (s->faulted) return -1;

    for (i = 0; i < CACHE_CHUNKS; i++)
    {
        if (s->cache[i].index == index) { s->cache[i].stamp = ++s->clock; return i; }
        if (s->cache[i].stamp < s->cache[victim].stamp) victim = i;
    }
    if (!s->cache[victim].data && !(s->cache[victim].data = malloc(CHUNK))) return -1;
    want = (ULONG)(s->size - off < CHUNK ? s->size - off : CHUNK);
    if ((ret = guarded_read(s->obj, off, s->cache[victim].data, want, &got)) < 0)
    {
        s->cache[victim].index = ~0ull;
        if (ret == -2)
        {
            /* Whatever locks the original held are lost; it is not safe to enter again. */
            s->faulted = 1;
            snprintf(last_error, sizeof(last_error),
                    "the original DLL crashed while reading the movie (exception %#lx at offset %llu)",
                    guard.code, (unsigned long long)off);
        }
        return -1;
    }
    s->cache[victim].index = index;
    s->cache[victim].len = got;
    s->cache[victim].stamp = ++s->clock;
    return victim;
}

int orig_stream_read(struct orig_stream *s, uint64_t offset, uint8_t *dst, int size)
{
    int done = 0;

    if (offset >= s->size) return 0;
    if (offset + size > s->size) size = (int)(s->size - offset);
    EnterCriticalSection(&s->lock);
    while (done < size)
    {
        uint64_t pos = offset + done;
        int in_chunk = (int)(pos % CHUNK), slot, n;

        if ((slot = load_chunk(s, pos / CHUNK)) < 0) { done = done ? done : -1; break; }
        n = s->cache[slot].len - in_chunk;
        if (n <= 0) break;
        if (n > size - done) n = size - done;
        memcpy(dst + done, s->cache[slot].data + in_chunk, n);
        done += n;
    }
    LeaveCriticalSection(&s->lock);
    return done;
}

int orig_stream_faulted(struct orig_stream *s) { return s->faulted; }

void orig_stream_test_break(struct orig_stream *s) { s->obj->vtbl_bytestream = (void **)8; }

void orig_stream_close(struct orig_stream *s)
{
    int i;
    if (!s) return;
    CloseHandle(s->obj->file);
    s->obj->file = NULL;
    for (i = 0; i < CACHE_CHUNKS; i++) free(s->cache[i].data);
    DeleteCriticalSection(&s->lock);
    free(s);   /* s->obj is intentionally leaked, see orig_stream_open */
}
