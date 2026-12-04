/* Replacement TrainSimMovieMF.dll for JR EAST Train Simulator.
 *
 * Implements the functions the game imports (see docs/HOW_IT_WORKS.md)
 * without Media Foundation's rate-0 playback: the route movie is decoded by
 * a bundled FFmpeg on a background thread (decoder.c), decrypted through the
 * original DLL kept next to this one as TrainSimMovieMF_orig.dll
 * (orig_stream.c), and the frames the game asks for are copied into NV12
 * textures on the game's own D3D11 device. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdarg.h>
#include <stdio.h>
#include "decoder.h"
#include "orig_stream.h"
#include "startup.h"
#include "log.h"

#define ORIG_DLL L"TrainSimMovieMF_orig.dll"
/* mod/install.sh tells our DLL from the game's by this text. */
__attribute__((used)) static const char mod_identity[] = "jreast-linux-mod:TrainSimMovieMF";
/* Textures kept ready. The game shows two neighbouring frames per draw. */
#define TEX_RING 8

struct tex
{
    int frame;
    ID3D11Texture2D *texture;           /* NV12, or the luma plane in planar mode */
    ID3D11Texture2D *chroma_texture;    /* planar mode only */
    ID3D11ShaderResourceView *luma, *chroma;
};

static HMODULE self;
static struct orig_stream *stream;
static struct decoder *decoder;
static ID3D11Device *device;
static struct tex ring[TEX_RING];
static struct tex *bound[2];
static int target;
static int planar;         /* textures are separate luma and chroma planes (the driver refused NV12) */
static int force_planar;   /* set when TrainSimMovieMF_mod.planar exists next to the DLL: test the fallback */
static int textures_failed;/* neither kind could be created for this route: stop trying */
static int debug_marker;   /* set when TrainSimMovieMF_mod.debug exists next to the DLL: diagonal-stripe test picture */

static void release_textures(void);

/* ---- per-route figures for the log ---------------------------------------- */

#define STATUS_INTERVAL_MS 10000   /* provisional summary line */
#define DETAIL_INTERVAL_MS 2000    /* verbose status line */
#define LEAD_INTERVAL_MS 100
#define STALL_DRAWS 30             /* a run of draws without the wanted frame worth a line */
#define STALL_LINES_MAX 20
#define SNAPSHOT_INTERVAL_MS 1000  /* how often the decoder's time figures are noted while all is well */

/* The decoder's time figures at one moment. A stall is reported against the
 * older of the last two taken before it began, so the report also covers the
 * second or two in which the frames kept ahead were being used up. */
struct snapshot { DWORD at; struct decoder_times times; };

static struct
{
    double first_shown;                 /* seconds of game uptime; 0 until a frame is on screen */
    int draws, missing, uploads;
    int run, longest_run;               /* draws in a row that lacked a wanted frame */
    int min_lead;                       /* smallest number of decoded frames ahead while driving forward, -1 = none seen */
    int stall_lines;
    int fault_told;                     /* the original crashing mid-route has been reported */
    int last_frame;
    DWORD last_status, last_detail, last_lead, jumped_at;
    struct snapshot snap_old, snap_new, stall_base;
    int snap_valid;
} route;

static void route_reset(void)
{
    memset(&route, 0, sizeof(route));
    route.min_lead = -1;
    route.last_frame = -1;
}

/* One line with everything worth knowing about how the route video went. */
static void route_summary(int final)
{
    int decoded, seeks, lo, hi, damaged, damaged_frames[4] = {-1, -1, -1, -1};
    double busy, seconds;
    char lead[32], extra[96] = "", disk[96];
    struct decoder_times times;
    struct orig_stream_stats io;

    if (!decoder || !route.first_shown) return;
    decoder_get_times(decoder, &times);
    orig_stream_get_stats(stream, &io);
    snprintf(disk, sizeof(disk), ", slowest disk read %.0f ms%s", io.slowest_disk_read * 1000.0,
            io.readahead ? "" : ", READ-AHEAD OFF after a failed read");
    decoder_stats(decoder, &decoded, &seeks, &lo, &hi);
    busy = decoder_busy_seconds(decoder);
    damaged = decoder_damaged(decoder, damaged_frames, 4);
    seconds = mod_log_uptime() - route.first_shown;
    if (route.min_lead < 0) snprintf(lead, sizeof(lead), "not measured");
    else snprintf(lead, sizeof(lead), "%d frames", route.min_lead);
    if (damaged) snprintf(extra, sizeof(extra), ", %d DAMAGED frames (first at %d)", damaged, damaged_frames[0]);
#define SUMMARY_FMT "%d draws in %.0f s, %d missing frames (longest run %d draws), smallest forward lead %s, " \
        "%d seeks, %d frames decoded at %.1f ms each (%.0f frames/s while busy), longest wait for file data %.0f ms%s%s"
#define SUMMARY_ARGS route.draws, seconds, route.missing, route.longest_run, lead, seeks, decoded, \
        decoded ? busy * 1000.0 / decoded : 0.0, busy > 0 ? decoded / busy : 0.0, times.longest_read * 1000.0, disk, extra
    if (final) mod_log_close("route closed: " SUMMARY_FMT, SUMMARY_ARGS);
    else mod_log_status("route so far: at frame %d, " SUMMARY_FMT, target, SUMMARY_ARGS);
}

static void close_route(void)
{
    route_summary(1);
    release_textures();
    decoder_close(decoder);
    decoder = NULL;
    orig_stream_close(stream);
    stream = NULL;
}

/* ---- textures ----------------------------------------------------------- */

static void release_textures(void)
{
    int i;
    for (i = 0; i < TEX_RING; i++)
    {
        if (ring[i].luma) ID3D11ShaderResourceView_Release(ring[i].luma);
        if (ring[i].chroma) ID3D11ShaderResourceView_Release(ring[i].chroma);
        if (ring[i].texture) ID3D11Texture2D_Release(ring[i].texture);
        if (ring[i].chroma_texture) ID3D11Texture2D_Release(ring[i].chroma_texture);
        memset(&ring[i], 0, sizeof(ring[i]));
        ring[i].frame = -1;
    }
    if (device) { ID3D11Device_Release(device); device = NULL; }
    bound[0] = bound[1] = NULL;
}

/* Same shape as the original's pool slots: one NV12 texture with an R8 view of
 * the luma plane and an R8G8 view of the chroma plane. In planar mode the two
 * planes are separate R8 and R8G8 textures instead; the game's shader only
 * sees the two views, so it cannot tell the difference. */
static HRESULT create_ring(int as_planar)
{
    const struct decoder_info *info = decoder_get_info(decoder);
    D3D11_TEXTURE2D_DESC desc = {0};
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {0};
    HRESULT hr;
    int i;

    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    for (i = 0; i < TEX_RING; i++)
    {
        ID3D11Texture2D *chroma_source;

        ring[i].frame = -1;
        desc.Width = info->width;
        desc.Height = info->height;
        desc.Format = as_planar ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_NV12;
        desc.BindFlags = as_planar ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &ring[i].texture))) return hr;
        chroma_source = ring[i].texture;
        if (as_planar)
        {
            desc.Width = info->width / 2;
            desc.Height = info->height / 2;
            desc.Format = DXGI_FORMAT_R8G8_UNORM;
            if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &ring[i].chroma_texture))) return hr;
            chroma_source = ring[i].chroma_texture;
        }
        view.Format = DXGI_FORMAT_R8_UNORM;
        if (FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)ring[i].texture,
                &view, &ring[i].luma))) return hr;
        view.Format = DXGI_FORMAT_R8G8_UNORM;
        if (FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)chroma_source,
                &view, &ring[i].chroma))) return hr;
    }
    return S_OK;
}

static HRESULT create_textures(ID3D11DeviceContext *ctx)
{
    const struct decoder_info *info = decoder_get_info(decoder);
    HRESULT hr = E_FAIL;

    ID3D11DeviceContext_GetDevice(ctx, &device);
    planar = force_planar;
    if (!planar && FAILED(hr = create_ring(0)))
    {
        ID3D11Device *keep = device;
        ID3D11Device_AddRef(keep);
        release_textures();
        device = keep;
        planar = 1;
        mod_log("the graphics driver refused NV12 video textures (error %#lx); using separate brightness and colour textures",
                (unsigned long)hr);
    }
    if (planar && FAILED(hr = create_ring(1))) return hr;
    mod_log_detail("created %d %s textures %dx%d", TEX_RING, planar ? "planar" : "NV12", info->width, info->height);
    return S_OK;
}

/* Copies one decoded picture (Y plane, then interleaved UV, `width` bytes per
 * row) into a ring slot. */
static void upload(ID3D11DeviceContext *ctx, struct tex *t, const uint8_t *data, const struct decoder_info *info)
{
    if (!planar)
    {
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)t->texture, 0, NULL, data,
                info->width, info->width * info->height * 3 / 2);
        return;
    }
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)t->texture, 0, NULL, data,
            info->width, info->width * info->height);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)t->chroma_texture, 0, NULL,
            data + (size_t)info->width * info->height, info->width, info->width * info->height / 2);
}

/* Returns the texture holding `frame`, uploading it if the decoder has it. */
static struct tex *get_frame(ID3D11DeviceContext *ctx, int frame)
{
    const struct decoder_info *info = decoder_get_info(decoder);
    struct tex *t = &ring[(unsigned)frame % TEX_RING];
    const uint8_t *data;

    if (t->frame == frame) return t;
    if (!(data = decoder_lock_frame(decoder, frame))) return NULL;
    if (debug_marker)
    {
        /* Test picture, identical for every frame: 45-degree stripes with a
         * thin horizontal tick line every 135 rows. Any vertical jump in how
         * the game maps the picture shows as a sideways break in the stripes. */
        static uint8_t *scratch;
        int x, y;
        if (!scratch && !(scratch = malloc(info->width * info->height * 3 / 2)))
        {
            decoder_unlock_frame(decoder);
            return NULL;
        }
        for (y = 0; y < info->height; y++)
            for (x = 0; x < info->width; x++)
                scratch[(size_t)y * info->width + x] = ((x + y) / 24) & 1 ? 210 : 50;
        memset(scratch + (size_t)info->width * info->height, 128, info->width * info->height / 2);
        upload(ctx, t, scratch, info);
    }
    else
        upload(ctx, t, data, info);
    decoder_unlock_frame(decoder);
    t->frame = frame;
    route.uploads++;
    return t;
}

/* ---- exports the game uses ---------------------------------------------- */

typedef HRESULT (WINAPI *mfstartup_fn)(ULONG, DWORD);
typedef HRESULT (WINAPI *mfshutdown_fn)(void);

static int startup_fixes_off;

HRESULT InitializeMF(void)
{
    /* Kept for parity with the original; nothing here needs Media Foundation. */
    HMODULE mf = LoadLibraryW(L"mfplat.dll");
    mfstartup_fn start = mf ? (mfstartup_fn)(void *)GetProcAddress(mf, "MFStartup") : NULL;
    WCHAR path[MAX_PATH];
    DWORD len = GetModuleFileNameW(self, path, MAX_PATH - 28);
    int kept, skipped, fixed, hooks, ticks, draws, expected, early, idle;

    while (len && path[len - 1] != L'\\' && path[len - 1] != L'/') len--;
    lstrcpyW(path + len, L"TrainSimMovieMF_mod.debug");
    debug_marker = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    lstrcpyW(path + len, L"TrainSimMovieMF_mod.planar");
    force_planar = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    if (force_planar) mod_log("planar textures forced (TrainSimMovieMF_mod.planar exists)");
    if (debug_marker) mod_log("test picture is on (TrainSimMovieMF_mod.debug exists): routes show stripes, not video");

    startup_stats(&kept, &skipped, &fixed, &hooks);
    startup_release_stats(&early, &idle);
    startup_loading_stats(&ticks, &draws, &expected);
    if (startup_fixes_off) mod_log("start-up fixes: off (JREAST_MOD_NO_STARTUP_FIXES is set)");
    else
    {
        startup_report();
        mod_log_detail("start-up fixes: %d import slots hooked, %d intro windows fixed", hooks, fixed);
    }
    mod_log_detail("DLL keeping: %d kept right now, %d unloads deferred, %d released on a name clash, %d released after idling",
            kept, skipped, early, idle);
    mod_log_detail("loading panel: %d load/unload calls seen, %d drawings, previous loading time %d ms", ticks, draws, expected);
    if (start) start(0x20070, 1);
    return S_OK;
}

HRESULT UninitializeMF(void)
{
    HMODULE mf = GetModuleHandleW(L"mfplat.dll");
    mfshutdown_fn stop = mf ? (mfshutdown_fn)(void *)GetProcAddress(mf, "MFShutdown") : NULL;
    int kept, skipped, fixed, hooks, early, idle;

    if (!startup_fixes_off)
    {
        startup_stats(&kept, &skipped, &fixed, &hooks);
        startup_release_stats(&early, &idle);
        int peak_dlls;
        double peak_mb;
        startup_kept_peak(&peak_dlls, &peak_mb);
        mod_log("DLL keeping: %d unloads deferred, %d released on a name clash, %d released after idling, %d still kept; "
                "at most %d DLLs kept at once (%.0f MB of address space)",
                skipped, early, idle, kept, peak_dlls, peak_mb);
        mod_log_detail("%d bare-name DLL requests", startup_bare_requests());
    }
    if (stop) stop();
    return S_OK;
}

HRESULT ShutdownMF(void)
{
    mod_log_detail("ShutdownMF");
    close_route();
    return S_OK;
}

HRESULT CreateMediaSession(void *device_manager, int budget)
{
    mod_log_detail("CreateMediaSession(%p, %d)", device_manager, budget);
    return S_OK;
}

/* A route that does not load leaves the game on its "Now loading" screen
 * behind an error window of its own that only says "Call failed" (observed
 * 2026-11-23). So this one failure gets a message window with the reason,
 * from its own thread so the game is not held up, and one at a time. */
static volatile LONG telling;

static DWORD WINAPI tell_thread(void *text)
{
    MessageBoxA(NULL, text, "jrets-linux (unofficial Linux mod)",
            MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    free(text);
    telling = 0;
    return 0;
}

static void route_failed(const char *name, const char *reason)
{
    char *text;
    HANDLE thread;

    mod_log("problem: route %s not opened: %s", name, reason);
    if (InterlockedExchange(&telling, 1)) return;
    if ((text = malloc(1024)))
    {
        snprintf(text, 1024,
                "The route video could not be loaded. The game shows an error window of its own "
                "for this (\"Call failed\"); choose Quit there.\n\nReason: %s\n\n"
                "Details are in TrainSimMovieMF_mod.log in the game folder.", reason);
        if ((thread = CreateThread(NULL, 0, tell_thread, text, 0, NULL))) { CloseHandle(thread); return; }
        free(text);
    }
    telling = 0;
}

HRESULT LoadMovieMediaSession(const WCHAR *path, UINT_PTR arg2, UINT_PTR arg3)
{
    const struct decoder_info *info;
    const WCHAR *base = path;
    char name[256];
    uint8_t head[8];
    int flag, i;

    /* The log gets the file name only, not where the game is installed. */
    for (i = 0; path[i]; i++) if (path[i] == L'\\' || path[i] == L'/') base = path + i + 1;
    WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof(name), NULL, NULL);
    name[sizeof(name) - 1] = 0;
    mod_log_detail("LoadMovieMediaSession(\"%s\", %#llx, %#llx)", name,
            (unsigned long long)arg2, (unsigned long long)arg3);

    if (decoder || stream) close_route();   /* the game normally calls ShutdownMF first */
    route_reset();
    textures_failed = 0;

    /* All shipped movies are encrypted (flag 1); fall back to plain if the
     * header does not come out as MP4. */
    for (flag = 1; flag >= 0; flag--)
    {
        if (!(stream = orig_stream_open(ORIG_DLL, path, flag)))
        {
            route_failed(name, orig_stream_error());
            return E_FAIL;
        }
        if (orig_stream_read(stream, 0, head, 8) == 8 && !memcmp(head + 4, "ftyp", 4)) break;
        if (orig_stream_faulted(stream))
        {
            route_failed(name, orig_stream_error());
            orig_stream_close(stream);
            stream = NULL;
            return E_FAIL;
        }
        orig_stream_close(stream);
        stream = NULL;
    }
    if (!stream)
    {
        route_failed(name, "the movie file is not readable as MP4, with or without decryption");
        return E_FAIL;
    }
    if (!(decoder = decoder_open(stream)))
    {
        route_failed(name, decoder_error());
        orig_stream_close(stream);
        stream = NULL;
        return E_FAIL;
    }
    info = decoder_get_info(decoder);
    mod_log("route %s: %dx%d, %.2f frames/s, %d frames, keyframes up to %d apart, cache %d frames", name,
            info->width, info->height, info->fps, info->total_frames, info->longest_keyframe_gap, info->cache_frames);
    mod_log_detail("keyframe interval %d, decrypt flag %d", info->keyframe_interval, flag);
    return S_OK;
}

HRESULT AllocateSampleMediaSession(int width, int height, int groups)
{
    mod_log_detail("AllocateSampleMediaSession(%d, %d, %d)", width, height, groups);
    return decoder ? S_OK : E_POINTER;
}

int GetKeyFrameInterval(void)
{
    return decoder ? decoder_get_info(decoder)->keyframe_interval : 1;
}

int GetTotalFrameNo(void)
{
    return decoder ? decoder_get_info(decoder)->total_frames : 0;
}

HRESULT JumpMediaSession(int frame)
{
    int ok;
    if (!decoder) return E_POINTER;
    target = frame;
    decoder_set_target(decoder, frame);
    ok = decoder_wait_frame(decoder, frame + 1, 2000);
    route.jumped_at = GetTickCount();
    if (ok) mod_log_detail("JumpMediaSession(%d) ready", frame);
    else mod_log("problem: jump to frame %d: the frame was not decoded within 2 s", frame);
    return S_OK;
}

HRESULT UpdateSamplePoolMediaSession(int frame)
{
    if (!decoder) return E_POINTER;
    if (frame != target)
    {
        target = frame;
        decoder_set_target(decoder, frame);
    }
    return S_OK;
}

HRESULT SetSRV(ID3D11DeviceContext *ctx, int frame_a, int frame_b)
{
    int frames[2] = { frame_a < 0 ? 0 : frame_a, frame_b < 0 ? 0 : frame_b }, i, missing = 0;
    DWORD now;

    if (!decoder || !ctx) return E_POINTER;
    if (textures_failed) return E_FAIL;
    if (!device && FAILED(create_textures(ctx)))
    {
        mod_log("problem: could not create the video textures; the route video stays blank");
        release_textures();
        textures_failed = 1;    /* until the next route: no point retrying on every draw */
        return E_FAIL;
    }
    route.draws++;
    if (!route.fault_told && orig_stream_faulted(stream))
    {
        route.fault_told = 1;
        mod_log("problem: %s; the video stops where it is", orig_stream_error());
    }
    for (i = 0; i < 2; i++)
    {
        struct tex *t = get_frame(ctx, frames[i]);
        if (t) bound[i] = t;       /* else keep showing the previous one, as the original does */
        else missing++;
    }
    route.missing += missing;
    now = GetTickCount();
    if (missing)
    {
        if (++route.run > route.longest_run) route.longest_run = route.run;
        if (route.run == 1) route.stall_base = route.snap_old;
    }
    else
    {
        if (route.run >= STALL_DRAWS && route.stall_lines < STALL_LINES_MAX)
        {
            struct decoder_times t;
            const struct decoder_times *b = &route.stall_base.times;
            double window = (now - route.stall_base.at) / 1000.0, idle;

            decoder_get_times(decoder, &t);
            idle = window - (t.read - b->read) - (t.decode - b->decode) - (t.store - b->store)
                    - (t.lock - b->lock) - (t.seek - b->seek);
            route.stall_lines++;
            mod_log("problem: video stood still for %d draws before frame %d (decoder was behind)%s",
                    route.run, frames[0], route.stall_lines == STALL_LINES_MAX ? "; not reporting further ones" : "");
            /* What the decoder was held up by. Decoding runs on several
             * threads; the time given is how long the decoder waited for them. */
            if (route.snap_valid)
                mod_log("in the %.1f s up to then the decoder got %d frames out and spent %.2f s waiting for file data "
                        "(%d waits over 50 ms, longest of the route so far %.0f ms), %.2f s decoding, %.2f s storing frames, "
                        "%.2f s waiting for the game to copy frames, %.2f s seeking, %.2f s idle",
                        window, t.decoded - b->decoded, t.read - b->read, t.slow_reads - b->slow_reads,
                        t.longest_read * 1000.0, t.decode - b->decode, t.store - b->store, t.lock - b->lock,
                        t.seek - b->seek, idle > 0 ? idle : 0.0);
        }
        route.run = 0;
        if (!route.snap_valid || now - route.snap_new.at >= SNAPSHOT_INTERVAL_MS)
        {
            route.snap_old = route.snap_new;
            route.snap_new.at = now;
            decoder_get_times(decoder, &route.snap_new.times);
            if (!route.snap_valid) route.snap_old = route.snap_new;
            route.snap_valid = 1;
        }
    }
    if (bound[0] && bound[1])
    {
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &bound[0]->luma);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &bound[0]->chroma);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 2, 1, &bound[1]->luma);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 3, 1, &bound[1]->chroma);
        if (!route.first_shown)
        {
            route.first_shown = mod_log_uptime();
            mod_log("route video on screen");
            route.last_status = GetTickCount();
        }
    }
    if (now - route.last_lead >= LEAD_INTERVAL_MS)
    {
        /* How far the decoder is ahead, sampled while driving forward. Not
         * right after a jump (the window is still filling) and not at the
         * end of the movie (nothing left to decode). */
        int decoded, seeks, lo, hi;
        route.last_lead = now;
        if (route.last_frame >= 0 && frames[0] > route.last_frame && now - route.jumped_at > 1000)
        {
            decoder_stats(decoder, &decoded, &seeks, &lo, &hi);
            if (hi < decoder_get_info(decoder)->total_frames - 1)
            {
                int lead = hi > frames[1] ? hi - frames[1] : 0;
                if (route.min_lead < 0 || lead < route.min_lead) route.min_lead = lead;
            }
        }
        route.last_frame = frames[0];
    }
    if (mod_log_verbose() && now - route.last_detail >= DETAIL_INTERVAL_MS)
    {
        int decoded, seeks, lo, hi;
        decoder_stats(decoder, &decoded, &seeks, &lo, &hi);
        mod_log_detail("frame=%d/%d setsrv=%d missing=%d uploads=%d decoded=%d seeks=%d cache=%d..%d",
                frame_a, frame_b, route.draws, route.missing, route.uploads, decoded, seeks, lo, hi);
        route.last_detail = now;
    }
    if (route.first_shown && now - route.last_status >= STATUS_INTERVAL_MS)
    {
        route_summary(0);
        route.last_status = now;
    }
    return S_OK;
}

/* ---- exports the game does not import, kept for completeness ------------- */

HRESULT InitializeCom(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    return FAILED(hr) ? hr : S_OK;
}

HRESULT UninitializeCom(void) { CoUninitialize(); return S_OK; }
int GetCurKeyFrame(void) { return target; }
double GetFramerate(void) { return decoder ? 1000.0 / decoder_get_info(decoder)->fps : 0.0; }
const char *GetStatusString(void) { return ""; }
void DebugGetKeyFrameVec(void) {}
void DebugSampleKeyFrameNoMediaSession(void) {}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        int i;
        self = inst;
        for (i = 0; i < TEX_RING; i++) ring[i].frame = -1;
        DisableThreadLibraryCalls(inst);
        mod_log_init(inst);
        route_reset();
        /* JREAST_MOD_NO_STARTUP_FIXES=1 leaves the game's startup untouched. */
        startup_fixes_off = GetEnvironmentVariableW(L"JREAST_MOD_NO_STARTUP_FIXES", NULL, 0) != 0;
        if (!startup_fixes_off) startup_install(inst);
    }
    return TRUE;
}
