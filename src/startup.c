/* Two startup fixes, done by redirecting two of the game exe's imported
 * functions to ours (its import table is patched once at load):
 *
 * 1. Long white screen. The game stores menu graphics as resources inside
 *    DLLs and, for every single image, loads the DLL, copies one resource and
 *    frees the DLL again: well over a thousand load/unload cycles at startup,
 *    each expensive under Wine. Windows makes this cheap by keeping the
 *    file's contents ready after an unload; we get the same effect by
 *    deferring the unload itself. FreeLibrary is swallowed for DLLs from the
 *    game's own folder that export no functions (pure data containers), the
 *    swallowed calls are counted, and a DLL is released for real once the
 *    game has not used it for 3 s, or at once when the game asks by bare
 *    name for a different file of the same name. No names are hard-coded, so
 *    DLLs added by new route add-ons are covered.
 *
 * 2. Intro flickers against the menu. The intro plays in a child window of
 *    the game's render window, which is created without WS_CLIPCHILDREN, so
 *    under Wine parent and child paint the same pixels. We add the style when
 *    the render window is created.
 *
 * On top of fix 1, the same FreeLibrary hook gives us a regular foothold on
 * the game's main thread during the startup loading phase, which otherwise
 * neither draws nor processes window messages for half a minute:
 *
 * 3. Loading indication. A few times per second we draw a small progress
 *    panel onto the game's window, and let pending window-system messages be
 *    processed so the desktop does not flag the game as "not responding".
 *    JREAST_MOD_NO_LOADING_SCREEN=1 switches this off. It also stops for good
 *    as soon as loading pauses, so it cannot draw over the running game. */
#include "startup.h"
#include "log.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define RENDER_WINDOW_CLASS "TsX59ClassName2"

static HMODULE self_module;
static WCHAR game_dir[MAX_PATH];
static size_t game_dir_len;
static LONG n_frees_skipped, n_windows_fixed, n_hooks, n_ticks, n_draws;

static BOOL (WINAPI *real_FreeLibrary)(HMODULE);
static HWND (WINAPI *real_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int,
        HWND, HMENU, HINSTANCE, LPVOID);

/* Modules the game has freed but that we keep loaded, with the number of
 * unload calls swallowed for each, so they can be released for real later. */
#define MAX_KEPT 256
struct kept_module
{
    HMODULE module;
    LONG skipped;
    DWORD last_use;         /* tick of the last unload we deferred */
    DWORD size;             /* address space the DLL occupies */
    DWORD first_use, max_gap;   /* for the verbose log: when first kept, longest pause between uses */
    WCHAR path[MAX_PATH];
    const WCHAR *name;      /* file name part of path */
};
static struct kept_module kept[MAX_KEPT];
static LONG n_kept, n_released_early, n_released_idle, n_bare_requests;
static LONG peak_kept;
static ULONGLONG kept_bytes, peak_kept_bytes;
static volatile LONG keeping = 1, reaper_started;
/* Why a part is off, for the log; NULL while it is on. */
static const char *keeping_off, *intro_off, *panel_off;
/* A kept DLL is released for real once the game has not used it for this long. */
#define IDLE_RELEASE_MS 3000
#define REAPER_INTERVAL_MS 1000
static SRWLOCK kept_lock = SRWLOCK_INIT;

static BOOL in_game_dir(const WCHAR *path, DWORD len)
{
    return len && len < MAX_PATH && len > game_dir_len && !_wcsnicmp(path, game_dir, game_dir_len);
}

/* A DLL that exports no functions is a pure data container (the game keeps
 * images, sounds and track data in such DLLs). It has no state of its own
 * that an unload would reset, so keeping it loaded changes nothing the game
 * can observe. DLLs with code the game calls are never kept. */
static BOOL is_data_only(HMODULE module, DWORD *size)
{
    BYTE *base = (BYTE *)module;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    *size = nt->OptionalHeader.SizeOfImage;
    return !nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
}

/* Count one swallowed unload for `module`. Returns FALSE if the module is not
 * one we keep (not from the game folder, or no room). */
static BOOL keep_module(HMODULE module)
{
    WCHAR path[MAX_PATH];
    BOOL ok = FALSE;
    DWORD len, size;
    LONG i;

    AcquireSRWLockExclusive(&kept_lock);
    for (i = 0; i < n_kept && kept[i].module != module; i++) ;
    if (i == n_kept && n_kept < MAX_KEPT
            && is_data_only(module, &size)
            && (len = GetModuleFileNameW(module, path, MAX_PATH)) && in_game_dir(path, len))
    {
        WCHAR *name;
        kept[i].module = module;
        kept[i].skipped = 0;
        lstrcpyW(kept[i].path, path);
        for (name = kept[i].path + len; name > kept[i].path && name[-1] != L'\\' && name[-1] != L'/'; name--) ;
        kept[i].name = name;
        kept[i].size = size;
        kept[i].first_use = kept[i].last_use = GetTickCount();
        kept[i].max_gap = 0;
        n_kept++;
        kept_bytes += size;
        if (n_kept > peak_kept) peak_kept = n_kept;
        if (kept_bytes > peak_kept_bytes) peak_kept_bytes = kept_bytes;
    }
    if (i < n_kept)
    {
        DWORD now = GetTickCount();
        if (now - kept[i].last_use > kept[i].max_gap) kept[i].max_gap = now - kept[i].last_use;
        kept[i].skipped++;
        kept[i].last_use = now;
        ok = TRUE;
    }
    ReleaseSRWLockExclusive(&kept_lock);
    return ok;
}

/* Give back the unloads swallowed for one module (index i, lock held on
 * entry and exit; dropped around the real calls). */
static void release_at(LONG i)
{
    HMODULE module = kept[i].module;
    LONG count = kept[i].skipped;
    char name[64] = "";
    DWORD size = kept[i].size, used_for = kept[i].last_use - kept[i].first_use, gap = kept[i].max_gap;

    if (mod_log_verbose()) WideCharToMultiByte(CP_UTF8, 0, kept[i].name, -1, name, sizeof(name) - 1, NULL, NULL);

    kept_bytes -= kept[i].size;
    kept[i] = kept[--n_kept];
    if (i < n_kept) kept[i].name = kept[i].path + (kept[n_kept].name - kept[n_kept].path);
    ReleaseSRWLockExclusive(&kept_lock);
    mod_log_detail("released %s: %.1f MB, %d uses over %.1f s, longest pause between uses %.1f s",
            name, size / 1048576.0, (int)count, used_for / 1000.0, gap / 1000.0);
    while (count-- > 0) real_FreeLibrary(module);
    AcquireSRWLockExclusive(&kept_lock);
}

/* Releases kept DLLs the game has stopped using. Runs for the whole session. */
static DWORD WINAPI reaper_thread(void *arg)
{
    (void)arg;
    for (;;)
    {
        static LONG logged_kept;
        DWORD now;
        LONG i;

        Sleep(REAPER_INTERVAL_MS);
        now = GetTickCount();
        AcquireSRWLockExclusive(&kept_lock);
        for (i = n_kept - 1; i >= 0; i--)
            if (i < n_kept && now - kept[i].last_use > IDLE_RELEASE_MS)
            {
                release_at(i);
                n_released_idle++;
            }
        ReleaseSRWLockExclusive(&kept_lock);
        if (n_kept != logged_kept)
        {
            logged_kept = n_kept;
            mod_log_detail("DLL keeping: %d kept (%.0f MB of address space)", (int)n_kept, kept_bytes / 1048576.0);
        }
    }
    return 0;
}

/* The game is about to ask Windows for a DLL by bare name. Windows answers
 * such a request with any already-loaded module of that name, without looking
 * at the disk. If we are keeping a module of that name but the file Windows
 * would find is a different one (the game has a Station.dll per line, for
 * instance), release ours first so the game gets the file it means. */
static void before_load(const WCHAR *request)
{
    const WCHAR *p;
    WCHAR found[MAX_PATH];
    BOOL have_found = FALSE;
    LONG i;

    if (!keeping || !request) return;
    for (p = request; *p; p++) if (*p == L'\\' || *p == L'/' || *p == L':') return;   /* has a folder: unambiguous */
    n_bare_requests++;
    AcquireSRWLockExclusive(&kept_lock);
    /* Several kept DLLs can share the name (one Station.dll per line plus a
     * general one). Windows would answer with whichever was loaded first, so
     * every one that is not the file the search finds has to go. */
    for (i = 0; i < n_kept; i++)
    {
        size_t n = lstrlenW(request);
        /* same name, with or without the ".dll" the loader would add */
        if (_wcsicmp(kept[i].name, request)
                && !(!_wcsnicmp(kept[i].name, request, n) && !_wcsicmp(kept[i].name + n, L".dll")))
            continue;
        if (!have_found)
        {
            have_found = TRUE;
            if (!SearchPathW(NULL, request, L".dll", MAX_PATH, found, NULL)) found[0] = 0;
        }
        if (!found[0] || _wcsicmp(found, kept[i].path))
        {
            release_at(i);
            n_released_early++;
            i = -1;     /* the list changed while the lock was dropped: start over */
        }
    }
    ReleaseSRWLockExclusive(&kept_lock);
}

/* ---- loading indication -------------------------------------------------- */

#define PANEL_W 520
#define PANEL_H 96
#define DRAW_INTERVAL_MS 100
#ifndef LOADING_MAX_MS
#define LOADING_MAX_MS 300000   /* build with -DLOADING_MAX_MS=20000 to test giving up */
#endif

static HWND main_window, render_window;
static DWORD main_thread;
static BOOL loading_enabled;
static volatile LONG loading_over, loading_thread_started;
static DWORD loading_started, last_activity;
static LONG loading_expected_ms;   /* duration of the previous startup's loading, 0 if unknown */
static WCHAR state_path[MAX_PATH];

/* One line saying which of the optional parts are at work, and why not for
 * those that are off. Written once: when the initial load ends, or failing
 * that when the game first calls into the video part. */
void startup_report(void)
{
    static LONG done;
    char keep_text[96], intro_text[96], panel_text[96];

    if (InterlockedExchange(&done, 1)) return;
    if (keeping_off) snprintf(keep_text, sizeof(keep_text), "OFF (%s)", keeping_off);
    else snprintf(keep_text, sizeof(keep_text), "on");
    if (intro_off) snprintf(intro_text, sizeof(intro_text), "OFF (%s)", intro_off);
    else snprintf(intro_text, sizeof(intro_text), n_windows_fixed ? "applied" : "not applied yet (render window not seen)");
    if (panel_off) snprintf(panel_text, sizeof(panel_text), "off (%s)", panel_off);
    else snprintf(panel_text, sizeof(panel_text), "on");
    mod_log("start-up fixes: white-screen fix %s, intro fix %s, loading panel %s", keep_text, intro_text, panel_text);
}

static void loading_finish(void)
{
    HANDLE f;
    char buf[32];
    DWORD written, elapsed;

    if (InterlockedExchange(&loading_over, 1)) return;
    elapsed = GetTickCount() - loading_started;
    startup_report();
    if (!loading_started) mod_log("initial load: not measured (no way to tell when it ends)");
    else if (elapsed >= LOADING_MAX_MS)
        mod_log("problem: the end of the initial load was not detected within %d s; the loading panel stops updating and says so", LOADING_MAX_MS / 1000);
    else if (loading_expected_ms)
        mod_log("initial load took %.1f s (last time %.1f s)", elapsed / 1000.0, loading_expected_ms / 1000.0);
    else
        mod_log("initial load took %.1f s", elapsed / 1000.0);
    if (!state_path[0] || !loading_started || elapsed < 3000 || elapsed >= LOADING_MAX_MS) return;
    f = CreateFileW(state_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    WriteFile(f, buf, snprintf(buf, sizeof(buf), "%lu\n", elapsed), &written, NULL);
    CloseHandle(f);
}

/* gave_up: the last drawing, made when the hard limit is reached and this
 * thread is about to stop. Nothing will repaint the window until the game's
 * own loop runs, so what is left on screen must not look like progress. */
static void loading_draw(HWND window, BOOL gave_up)
{
    RECT client, panel, bar;
    HBRUSH back, track, fill;
    char text[64];
    HFONT font, old_font;
    HDC dc;
    DWORD elapsed = GetTickCount() - loading_started;
    int width;

    if (!GetClientRect(window, &client) || client.right < PANEL_W || client.bottom < PANEL_H * 2) return;
    /* DCX_CACHE without DCX_CLIPCHILDREN: draw over child windows too. The
     * game's render child covers the main window but shows nothing yet. */
    if (!(dc = GetDCEx(window, NULL, DCX_CACHE))) return;

    panel.left = (client.right - PANEL_W) / 2;
    panel.top = client.bottom - PANEL_H * 2;
    panel.right = panel.left + PANEL_W;
    panel.bottom = panel.top + PANEL_H;
    back = CreateSolidBrush(RGB(24, 28, 32));
    track = CreateSolidBrush(RGB(70, 76, 82));
    fill = CreateSolidBrush(RGB(60, 170, 90));
    FillRect(dc, &panel, back);

    bar.left = panel.left + 24;
    bar.right = panel.right - 24;
    bar.top = panel.bottom - 34;
    bar.bottom = panel.bottom - 20;
    FillRect(dc, &bar, track);
    width = bar.right - bar.left;
    if (gave_up)
    {
        /* No bar: a still picture of one would look like a frozen count. */
        FillRect(dc, &bar, back);
        snprintf(text, sizeof(text), "Still loading, far longer than usual");
    }
    else if (loading_expected_ms > 0 && elapsed < (DWORD)loading_expected_ms)
    {
        /* An estimate from how long loading took last time. */
        int percent = (int)(100LL * elapsed / loading_expected_ms);
        bar.right = bar.left + width * percent / 100;
        FillRect(dc, &bar, fill);
        snprintf(text, sizeof(text), "Loading game data...  %d %%", percent);
    }
    else
    {
        /* Nothing to estimate from (first start), or the estimate has run
         * out: show a moving block instead of a number that would sit at
         * 99 % for as long as the load goes on. */
        int pos = (int)((elapsed / 6) % (width - 80));
        bar.left += pos;
        bar.right = bar.left + 80;
        FillRect(dc, &bar, fill);
        snprintf(text, sizeof(text), loading_expected_ms > 0 ? "Loading game data, longer than last time..."
                                                             : "Loading game data...");
    }

    font = CreateFontA(-22, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, DEFAULT_QUALITY, 0, "Tahoma");
    old_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 235, 235));
    panel.top += 16;
    panel.bottom -= 44;
    DrawTextA(dc, text, -1, &panel, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, old_font);
    DeleteObject(font);
    DeleteObject(back);
    DeleteObject(track);
    DeleteObject(fill);
    ReleaseDC(window, dc);
}

static BOOL CALLBACK pick_largest_visible(HWND window, LPARAM param)
{
    HWND *best = (HWND *)param;
    RECT a, b;
    if (!IsWindowVisible(window) || !GetClientRect(window, &a)) return TRUE;
    if (!*best || (GetClientRect(*best, &b) && a.right * a.bottom > b.right * b.bottom)) *best = window;
    return TRUE;
}

/* Calls the game itself makes to look at its window messages, counted per
 * second. A steady stream of them means its main loop is running. */
#define LOOP_CALLS_PER_SECOND 30
/* The panel is drawn only while the game has not looked at its messages for
 * this long, so it can never sit on top of a game that is running. */
#define PANEL_QUIET_MS 500
static volatile LONG loop_calls;
static LONG loop_calls_seen;
static DWORD loop_last_change;
static LONG loop_calls_at_mark;
static DWORD loop_mark;

/* The game looks at its messages briefly while it sets up, then not at all
 * during the long loading stall, then every frame once its main loop runs.
 * Loading is over when the loop is running again after a stall was seen. If
 * no stall shows up within the first seconds, there is nothing to cover. */
#define NO_STALL_GIVE_UP_MS 15000
static int quiet_seconds;
static BOOL stall_seen;

static BOOL message_loop_running(DWORD now)
{
    LONG calls = loop_calls, delta;
    if (!loop_mark) { loop_mark = now; loop_calls_at_mark = calls; return FALSE; }
    if (now - loop_mark < 1000) return FALSE;
    delta = calls - loop_calls_at_mark;
    loop_mark = now;
    loop_calls_at_mark = calls;
    if (delta == 0) { if (++quiet_seconds >= 2) stall_seen = TRUE; }
    else quiet_seconds = 0;
    if (delta < LOOP_CALLS_PER_SECOND) return FALSE;
    return stall_seen || now - loading_started > NO_STALL_GIVE_UP_MS;
}

static BOOL (WINAPI *real_PeekMessageA)(MSG *, HWND, UINT, UINT, UINT);
static BOOL (WINAPI *real_PeekMessageW)(MSG *, HWND, UINT, UINT, UINT);
static BOOL (WINAPI *real_GetMessageA)(MSG *, HWND, UINT, UINT);
static BOOL (WINAPI *real_GetMessageW)(MSG *, HWND, UINT, UINT);

static BOOL WINAPI hook_PeekMessageA(MSG *m, HWND w, UINT a, UINT b, UINT f)
{ InterlockedIncrement(&loop_calls); return real_PeekMessageA(m, w, a, b, f); }
static BOOL WINAPI hook_PeekMessageW(MSG *m, HWND w, UINT a, UINT b, UINT f)
{ InterlockedIncrement(&loop_calls); return real_PeekMessageW(m, w, a, b, f); }
static BOOL WINAPI hook_GetMessageA(MSG *m, HWND w, UINT a, UINT b)
{ InterlockedIncrement(&loop_calls); return real_GetMessageA(m, w, a, b); }
static BOOL WINAPI hook_GetMessageW(MSG *m, HWND w, UINT a, UINT b)
{ InterlockedIncrement(&loop_calls); return real_GetMessageW(m, w, a, b); }

/* The game's main thread is busy loading and never draws, so the panel is
 * drawn from this thread on a timer. It ends itself when loading is over. */
static DWORD WINAPI loading_thread(void *arg)
{
    (void)arg;
    while (!loading_over)
    {
        DWORD now = GetTickCount();
        HWND window;
        MSG msg;

        BOOL gave_up = now - loading_started > LOADING_MAX_MS;

        /* Over when the game's own message loop is running again (it does
         * not look at its messages while loading), or after a hard limit. */
        if (message_loop_running(now))
        {
            loading_finish();
            break;
        }
        window = main_window;
        if (!window || !IsWindowVisible(window))
        {
            window = NULL;
            if (main_thread) EnumThreadWindows(main_thread, pick_largest_visible, (LPARAM)&window);
        }
        if (loop_calls != loop_calls_seen || !loop_last_change)
        {
            loop_calls_seen = loop_calls;
            loop_last_change = now;
        }
        if (window && loading_enabled && now - loop_last_change >= PANEL_QUIET_MS)
        {
            /* Which of the two actually reaches the screen depends on how far
             * the game has got with its render window; draw on both. */
            loading_draw(window, gave_up);
            if (render_window && render_window != window && IsWindowVisible(render_window))
                loading_draw(render_window, gave_up);
            n_draws++;
            GdiFlush();
            /* Looking at this thread's own (empty) message queue makes Wine
             * push pending window drawing to the screen. */
            PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);
        }
        if (gave_up)
        {
            loading_finish();
            break;
        }
        Sleep(DRAW_INTERVAL_MS);
    }
    return 0;
}

/* Called from the intercepted load/unload functions, i.e. from inside the
 * game's loading work, on the game's own threads. */
static void loading_tick(void)
{
    static DWORD last_pump;
    DWORD now;
    MSG msg;

    if (loading_over) return;
    now = GetTickCount();
    last_activity = now;
    n_ticks++;
    /* On the thread that owns the game window: let pending window-system
     * events be handled (without taking any message out of the game's queue),
     * so the desktop does not flag the game as not responding. */
    if (main_thread && GetCurrentThreadId() == main_thread && now - last_pump >= 200)
    {
        last_pump = now;
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);
    }
}

static HMODULE (WINAPI *real_LoadLibraryA)(LPCSTR);
static HMODULE (WINAPI *real_LoadLibraryW)(LPCWSTR);
static HMODULE (WINAPI *real_LoadLibraryExA)(LPCSTR, HANDLE, DWORD);

static void before_load_a(LPCSTR name)
{
    WCHAR wide[MAX_PATH];
    if (name && MultiByteToWideChar(CP_ACP, 0, name, -1, wide, MAX_PATH)) before_load(wide);
}

static HMODULE WINAPI hook_LoadLibraryA(LPCSTR name)
{
    loading_tick();
    before_load_a(name);
    return real_LoadLibraryA(name);
}

static HMODULE WINAPI hook_LoadLibraryW(LPCWSTR name)
{
    loading_tick();
    before_load(name);
    return real_LoadLibraryW(name);
}

static HMODULE WINAPI hook_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    loading_tick();
    before_load_a(name);
    return real_LoadLibraryExA(name, file, flags);
}

static BOOL WINAPI hook_FreeLibrary(HMODULE module)
{
    /* Data-file and image-resource mappings have low bits set in the handle;
     * leave those to the system. */
    if (keeping && !InterlockedExchange(&reaper_started, 1))
    {
        /* Without the reaper nothing would ever be released: keep nothing then. */
        HANDLE thread = CreateThread(NULL, 0, reaper_thread, NULL, 0, NULL);
        if (thread) CloseHandle(thread);
        else { keeping = 0; keeping_off = "its release thread could not be started"; }
    }
    if (keeping && module && !((ULONG_PTR)module & 3) && module != self_module && keep_module(module))
    {
        InterlockedIncrement(&n_frees_skipped);
        loading_tick();
        return TRUE;
    }
    return real_FreeLibrary(module);
}

static HWND WINAPI hook_CreateWindowExA(DWORD ex_style, LPCSTR class_name, LPCSTR window_name,
        DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param)
{
    /* class_name may be an atom (small integer) instead of a string */
    if ((ULONG_PTR)class_name > 0xffff && !strcmp(class_name, RENDER_WINDOW_CLASS)
            && !(style & WS_CLIPCHILDREN))
    {
        style |= WS_CLIPCHILDREN;
        InterlockedIncrement(&n_windows_fixed);
    }
    {
        HWND window = real_CreateWindowExA(ex_style, class_name, window_name, style, x, y, w, h,
                parent, menu, instance, param);
        if (window && (ULONG_PTR)class_name > 0xffff)
        {
            if (!strcmp(class_name, RENDER_WINDOW_CLASS)) render_window = window;
            else if (!parent && !main_window) main_window = window;
            if (!main_thread) main_thread = GetCurrentThreadId();
        }
        if (window && !loading_over && !InterlockedExchange(&loading_thread_started, 1))
        {
            HANDLE thread;
            loading_started = last_activity = GetTickCount();
            if ((thread = CreateThread(NULL, 0, loading_thread, NULL, 0, NULL))) CloseHandle(thread);
            else { panel_off = "its thread could not be started"; loading_enabled = FALSE; loading_finish(); }
        }
        return window;
    }
}

/* Replace every slot in `module`'s import table that currently points at
 * `target` with `replacement`. Returns the number of slots changed. */
static int patch_imports(HMODULE module, void *target, void *replacement)
{
    BYTE *base = (BYTE *)module;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *desc;
    int changed = 0;

    if (!dir.VirtualAddress || !target) return 0;
    for (desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); desc->Name; desc++)
    {
        void **slot = (void **)(base + desc->FirstThunk);
        for (; *slot; slot++)
        {
            DWORD old;
            if (*slot != target) continue;
            if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) continue;
            *slot = replacement;
            VirtualProtect(slot, sizeof(*slot), old, &old);
            changed++;
        }
    }
    return changed;
}

void startup_install(HMODULE self)
{
    HMODULE exe = GetModuleHandleW(NULL);
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll"), user32 = GetModuleHandleW(L"user32.dll");
    DWORD len;

    self_module = self;
    len = GetModuleFileNameW(exe, game_dir, MAX_PATH);
    while (len && game_dir[len - 1] != L'\\' && game_dir[len - 1] != L'/') len--;
    game_dir[len] = 0;
    game_dir_len = len;
    if (!len)
    {
        keeping = 0;
        loading_over = 1;
        keeping_off = intro_off = panel_off = "the game's folder could not be determined";
        return;
    }

    loading_enabled = !GetEnvironmentVariableW(L"JREAST_MOD_NO_LOADING_SCREEN", NULL, 0);
    if (!loading_enabled) panel_off = "JREAST_MOD_NO_LOADING_SCREEN is set";
    if (len + 28 < MAX_PATH)
    {
        HANDLE f;
        lstrcpyW(state_path, game_dir);
        lstrcpyW(state_path + len, L"TrainSimMovieMF_mod.state");
        f = CreateFileW(state_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE)
        {
            char buf[32] = {0};
            DWORD got = 0;
            ReadFile(f, buf, sizeof(buf) - 1, &got, NULL);
            CloseHandle(f);
            loading_expected_ms = atol(buf);
            if (loading_expected_ms < 3000 || loading_expected_ms > LOADING_MAX_MS) loading_expected_ms = 0;
        }
    }

    if (kernel32)
    {
        int free_hooks;
        real_FreeLibrary = (void *)GetProcAddress(kernel32, "FreeLibrary");
        n_hooks += free_hooks = patch_imports(exe, (void *)real_FreeLibrary, (void *)hook_FreeLibrary);
        if (!free_hooks)
        {
            keeping = 0;
            keeping_off = "the game's unload call was not found";
        }
        real_LoadLibraryA = (void *)GetProcAddress(kernel32, "LoadLibraryA");
        real_LoadLibraryW = (void *)GetProcAddress(kernel32, "LoadLibraryW");
        real_LoadLibraryExA = (void *)GetProcAddress(kernel32, "LoadLibraryExA");
        n_hooks += patch_imports(exe, (void *)real_LoadLibraryA, (void *)hook_LoadLibraryA);
        n_hooks += patch_imports(exe, (void *)real_LoadLibraryW, (void *)hook_LoadLibraryW);
        n_hooks += patch_imports(exe, (void *)real_LoadLibraryExA, (void *)hook_LoadLibraryExA);
    }
    else { keeping = 0; keeping_off = "kernel32 was not found"; }
    if (!user32)
    {
        loading_enabled = FALSE;
        loading_over = 1;
        intro_off = panel_off = "user32 was not found";
    }
    else
    {
        int window_hooks;
        real_CreateWindowExA = (void *)GetProcAddress(user32, "CreateWindowExA");
        n_hooks += window_hooks = patch_imports(exe, (void *)real_CreateWindowExA, (void *)hook_CreateWindowExA);
        if (!window_hooks)
        {
            /* The panel's thread is started from the window hook. */
            loading_enabled = FALSE;
            loading_over = 1;
            intro_off = panel_off = "the game's window-creation call was not found";
        }
        {
            int loop_hooks = 0;
            real_PeekMessageA = (void *)GetProcAddress(user32, "PeekMessageA");
            real_PeekMessageW = (void *)GetProcAddress(user32, "PeekMessageW");
            real_GetMessageA = (void *)GetProcAddress(user32, "GetMessageA");
            real_GetMessageW = (void *)GetProcAddress(user32, "GetMessageW");
            loop_hooks += patch_imports(exe, (void *)real_PeekMessageA, (void *)hook_PeekMessageA);
            loop_hooks += patch_imports(exe, (void *)real_PeekMessageW, (void *)hook_PeekMessageW);
            loop_hooks += patch_imports(exe, (void *)real_GetMessageA, (void *)hook_GetMessageA);
            loop_hooks += patch_imports(exe, (void *)real_GetMessageW, (void *)hook_GetMessageW);
            n_hooks += loop_hooks;
            /* Without a way to tell when loading ends, never draw the panel. */
            if (!loop_hooks)
            {
                loading_enabled = FALSE;
                loading_over = 1;
                if (!panel_off) panel_off = "no way to tell when loading ends";
            }
        }
    }
}

void startup_loading_stats(int *ticks, int *draws, int *expected_ms)
{
    *ticks = n_ticks;
    *draws = n_draws;
    *expected_ms = loading_expected_ms;
}

void startup_release_stats(int *early, int *idle) { *early = n_released_early; *idle = n_released_idle; }
void startup_kept_peak(int *dlls, double *megabytes) { *dlls = peak_kept; *megabytes = peak_kept_bytes / 1048576.0; }
int startup_bare_requests(void) { return n_bare_requests; }

void startup_stats(int *kept_loaded, int *frees_skipped, int *windows_fixed, int *hooks)
{
    *kept_loaded = n_kept;
    *frees_skipped = n_frees_skipped;
    *windows_fixed = n_windows_fixed;
    *hooks = n_hooks;
}
