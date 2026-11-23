#include "log.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bcrypt.h>

/* SHA-256 of the original TrainSimMovieMF.dll the mod was developed against.
 * Only a note in the log: whether an original can be used is decided by
 * orig_stream.c from its contents. Same value as in mod/install.sh. */
#define KNOWN_ORIG_DLL "97cb48941f318eaf61714e66816219004dba6c309dd050bcec38eef8e991430f"

#ifndef MOD_VERSION
#define MOD_VERSION "unversioned"
#endif

#define SESSION_MARK "=== session "
#define KEEP_SESSIONS 5                 /* including the one being written */
#define KEEP_BYTES (1024 * 1024)        /* of older sessions */

enum kind { LINE, DETAIL, STATUS, CLOSE };

static HMODULE self;
static CRITICAL_SECTION cs;
static HANDLE file = INVALID_HANDLE_VALUE;
static int opened, verbose;
static LONGLONG status_offset = -1;     /* where a pending status line starts */
static ULONGLONG process_start;         /* FILETIME units */

static void sibling_path(WCHAR *path, const WCHAR *name)
{
    DWORD len = GetModuleFileNameW(self, path, MAX_PATH - 32);
    while (len && path[len - 1] != L'\\' && path[len - 1] != L'/') len--;
    lstrcpyW(path + len, name);
}

static ULONGLONG now_filetime(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

double mod_log_uptime(void)
{
    return (double)(LONGLONG)(now_filetime() - process_start) / 1e7;
}

void mod_log_init(HMODULE module)
{
    FILETIME created, a, b, c;
    WCHAR path[MAX_PATH];

    self = module;
    InitializeCriticalSection(&cs);
    if (GetProcessTimes(GetCurrentProcess(), &created, &a, &b, &c))
        process_start = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
    else process_start = now_filetime();
    sibling_path(path, L"TrainSimMovieMF_mod.verbose");
    verbose = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES
            || GetEnvironmentVariableW(L"JREAST_MOD_VERBOSE", NULL, 0);
}

int mod_log_verbose(void) { return verbose; }

/* The part of the existing log worth keeping: the newest KEEP_SESSIONS - 1
 * sessions, fewer if they are larger than KEEP_BYTES. Returns a malloc'd
 * buffer (or NULL) and its length. */
static char *read_kept_sessions(const WCHAR *path, DWORD *kept_len)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    char *buf, *keep = NULL;
    DWORD got = 0, i, mark = strlen(SESSION_MARK);
    int sessions = 0;

    *kept_len = 0;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(f, &size) || size.QuadPart > 16 * KEEP_BYTES || !(buf = malloc(size.LowPart + 1)))
    {
        CloseHandle(f);
        return NULL;
    }
    if (!ReadFile(f, buf, size.LowPart, &got, NULL)) got = 0;
    CloseHandle(f);
    /* Walk back over the session headers, each at the start of a line. */
    for (i = got; i-- > 0;)
    {
        if (buf[i] != '=' || (i && buf[i - 1] != '\n') || got - i < mark || memcmp(buf + i, SESSION_MARK, mark))
            continue;
        if (got - i > KEEP_BYTES) break;
        keep = buf + i;
        if (++sessions >= KEEP_SESSIONS - 1) break;
    }
    if (!keep) { free(buf); return NULL; }
    *kept_len = got - (DWORD)(keep - buf);
    memmove(buf, keep, *kept_len);
    return buf;
}

/* Name of the Proton build, from the last path component of the first entry
 * Steam puts in STEAM_COMPAT_TOOL_PATHS (the rest of the path is nobody's
 * business in a log people paste into bug reports). */
static void proton_name(char *out, size_t size)
{
    char paths[1024], *end, *start;
    DWORD len = GetEnvironmentVariableA("STEAM_COMPAT_TOOL_PATHS", paths, sizeof(paths));

    snprintf(out, size, "unknown compatibility tool");
    if (!len || len >= sizeof(paths)) return;
    if ((end = strchr(paths, ':'))) *end = 0;
    len = strlen(paths);
    while (len && paths[len - 1] == '/') paths[--len] = 0;
    start = strrchr(paths, '/');
    snprintf(out, size, "%s", start ? start + 1 : paths);
}

/* SHA-256 of a file as 64 hex digits. Returns 0 if it cannot be read. */
static int file_sha256(const WCHAR *path, char hex[65])
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
            FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    BYTE digest[32], *buf = NULL;
    DWORD got;
    int ok = 0, i;

    if (f == INVALID_HANDLE_VALUE) return 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0
            && BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) >= 0
            && (buf = malloc(1 << 20)))
    {
        ok = 1;
        while (ReadFile(f, buf, 1 << 20, &got, NULL) && got)
            if (BCryptHashData(hash, buf, got, 0) < 0) { ok = 0; break; }
        if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) ok = 0;
    }
    free(buf);
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    for (i = 0; ok && i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return ok;
}

/* Which game files this session ran with: the first 12 digits of each file's
 * SHA-256. The exe changes with every game update and the mod usually keeps
 * working, so it gets no verdict; for the original DLL the line says whether it is the
 * one the mod was developed with. */
static int files_line(char *out, size_t size)
{
    WCHAR path[MAX_PATH];
    char exe[65] = "", dll[65] = "", exe_text[32], dll_text[96];

    if (GetModuleFileNameW(NULL, path, MAX_PATH) && file_sha256(path, exe)) snprintf(exe_text, sizeof(exe_text), "%.12s", exe);
    else snprintf(exe_text, sizeof(exe_text), "not readable");
    sibling_path(path, L"TrainSimMovieMF_orig.dll");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        snprintf(dll_text, sizeof(dll_text), "MISSING, routes will not load; run the install script again");
    else if (!file_sha256(path, dll)) snprintf(dll_text, sizeof(dll_text), "not readable");
    else snprintf(dll_text, sizeof(dll_text), "%.12s (%s)", dll,
            strcmp(dll, KNOWN_ORIG_DLL) ? "not the version the mod was developed with" : "known");
    return snprintf(out, size, "           game exe %s, original DLL %s\n", exe_text, dll_text);
}

static void put(const char *text, int len)
{
    DWORD written;
    WriteFile(file, text, len, &written, NULL);
}

static void open_log(void)
{
    WCHAR path[MAX_PATH];
    char header[512], proton[128], *kept;
    const char *(*wine_version)(void) = NULL;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    SYSTEMTIME t;
    DWORD kept_len;

    opened = 1;
    sibling_path(path, L"TrainSimMovieMF_mod.log");
    kept = read_kept_sessions(path, &kept_len);
    file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) { free(kept); return; }
    if (kept)
    {
        put(kept, kept_len);
        if (kept_len && kept[kept_len - 1] != '\n') put("\n", 1);
        free(kept);
    }
    if (ntdll) wine_version = (void *)GetProcAddress(ntdll, "wine_get_version");
    proton_name(proton, sizeof(proton));
    GetLocalTime(&t);
    put(header, snprintf(header, sizeof(header),
            SESSION_MARK "%04d-%02d-%02d %02d:%02d:%02d | mod %s | %s | %s%s%s\n",
            t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, MOD_VERSION, proton,
            wine_version ? "Wine " : "not Wine", wine_version ? wine_version() : "",
            verbose ? " | verbose" : ""));
    put(header, files_line(header, sizeof(header)));
}

static void emit(enum kind kind, const char *fmt, va_list ap)
{
    char buf[768];
    LARGE_INTEGER pos, zero = {0};
    int n;

    if (kind == DETAIL && !verbose) return;
    if (!self) return;
    EnterCriticalSection(&cs);
    if (!opened) open_log();
    if (file != INVALID_HANDLE_VALUE)
    {
        if (status_offset >= 0 && !verbose && (kind == STATUS || kind == CLOSE))
        {
            pos.QuadPart = status_offset;
            SetFilePointerEx(file, pos, NULL, FILE_BEGIN);
            SetEndOfFile(file);
        }
        status_offset = -1;
        if (kind == STATUS && SetFilePointerEx(file, zero, &pos, FILE_CURRENT)) status_offset = pos.QuadPart;
        n = snprintf(buf, sizeof(buf), "%9.2f  ", mod_log_uptime());
        n += vsnprintf(buf + n, sizeof(buf) - n - 2, fmt, ap);
        if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
        buf[n++] = '\n';
        put(buf, n);
    }
    LeaveCriticalSection(&cs);
}

#define EMITTER(name, kind) \
    void name(const char *fmt, ...) { va_list ap; va_start(ap, fmt); emit(kind, fmt, ap); va_end(ap); }
EMITTER(mod_log, LINE)
EMITTER(mod_log_detail, DETAIL)
EMITTER(mod_log_status, STATUS)
EMITTER(mod_log_close, CLOSE)
