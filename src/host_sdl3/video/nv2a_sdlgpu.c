/**
 * SDL3 GPU renderer for the NV2A pushbuffer executor: the same interface and
 * behaviour as the D3D11 renderer (nv2a_d3d11.h, nv2a_d3d11.c), on Vulkan,
 * Direct3D 12 or Metal through SDL3. Built with XBOXRECOMP_RENDERER=SDL3_GPU.
 *
 * The pieces are the D3D11 renderer's -- surfaces keyed by physical address,
 * a content-hashed texture cache, one uber shader for the register combiners,
 * CPU-write synchronisation, write-back at flips, presentation -- and so are
 * their comments there. What differs is how work reaches the GPU:
 *
 *   SDL3 GPU records copies and draws in separate passes, and a buffer can be
 *   written only in a copy pass. A draw's vertex and index data is therefore
 *   appended to mapped transfer buffers as the draw arrives, and the draw is
 *   recorded into a list for the current target (a "batch"). Changing target,
 *   copying or uploading anything else, reading back or presenting ends the
 *   batch: one copy pass uploads its vertex and index data, then its render
 *   pass replays the draws. Every other upload or copy ends the batch first,
 *   so GPU work happens in exactly the order the executor asked for it.
 *
 * Differences from the D3D11 renderer, all for SDL3 GPU's sake: targets are
 * single-sample (SDL cannot sample multisampled textures, which the depth
 * reads need) -- render scale supersampling remains; border addressing is
 * done in the shader (PSB); there are no occlusion queries, so the
 * NV2A's z-pass pixel count is counted by a pass of its own (zpass_*).
 *
 * Everything here runs on the one thread that executes the pushbuffer, which
 * also opens the window and handles its events (fb_window_sdl.c).
 */
#include <SDL3/SDL.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "platform/frame_limit.h"
#include <string.h>

#include "nv2a_d3d11.h"
#include "nv2a_pacing.h"
#include "fb_present.h"
#include "fb_window_sdl.h"
#include "platform/recomp_profile.h"
#include "../d3d/d3d8_swizzle.h"
#include "../kernel/kernel.h"
#include "nv2a_render_common.h"
#include "nv2a_sampler_cache.h"
#include "nv2a_texture_hash.h"
#include <SDL3/SDL_intrin.h>

#include "sdlgpu/ub_vs.spirv.h"
#include "sdlgpu/ps_main.spirv.h"
#include "sdlgpu/ps_wdepth.spirv.h"
#include "sdlgpu/ps_main_flat.spirv.h"
#include "sdlgpu/ps_wdepth_flat.spirv.h"
#include "sdlgpu/present_vs.spirv.h"
#include "sdlgpu/present_ps.spirv.h"
#include "sdlgpu/clear_vs.spirv.h"
#include "sdlgpu/clear_ps.spirv.h"
#include "sdlgpu/y16_vs.spirv.h"
#include "sdlgpu/y16_ps.spirv.h"
#ifdef XBOXRECOMP_DEPTH_VIEW_SHADER
#include "sdlgpu/y16d_ps.spirv.h"
#endif
#if defined(_WIN32)
#include "sdlgpu/ub_vs.dxil.h"
#include "sdlgpu/ps_main.dxil.h"
#include "sdlgpu/ps_wdepth.dxil.h"
#include "sdlgpu/ps_main_flat.dxil.h"
#include "sdlgpu/ps_wdepth_flat.dxil.h"
#include "sdlgpu/present_vs.dxil.h"
#include "sdlgpu/present_ps.dxil.h"
#include "sdlgpu/clear_vs.dxil.h"
#include "sdlgpu/clear_ps.dxil.h"
#include "sdlgpu/y16_vs.dxil.h"
#include "sdlgpu/y16_ps.dxil.h"
#ifdef XBOXRECOMP_DEPTH_VIEW_SHADER
#include "sdlgpu/y16d_ps.dxil.h"
#endif
#define DXIL(name) name##_dxil, sizeof name##_dxil
#else
#define DXIL(name) NULL, 0
#endif

extern ptrdiff_t xbox_GetMemoryOffset(void);

#define CONTIG_BASE 0x80000000u
#define CONTIG_SIZE 0x04000000u
#define GUEST_W 640u
#define GUEST_H 480u

static SDL_GPUDevice *s_dev;
static SDL_Window *s_window;
static int s_init_state;               /* 0 untried, 1 ok, -1 failed */
/* What records commands is per thread (_Thread_local): the drawing thread records the title's frame while the image
 * thread (show_run) records a frame in between, each into a command buffer of its own. */
static _Thread_local SDL_GPUCommandBuffer *s_cmd;
static _Thread_local uint32_t s_cmd_serial = 1;      /* bumped per command buffer */

static int64_t qpc(void) { return (int64_t)SDL_GetPerformanceCounter(); }
static int64_t qpf(void) { return (int64_t)SDL_GetPerformanceFrequency(); }

static void fail(const char *what)
{
    fprintf(stderr, "[SDLGPU] %s failed: %s\n", what, SDL_GetError());
    fflush(stderr);
}

/* SDL's own GPU errors (failed buffer maps, device loss) go to the debugger on
 * a GUI-subsystem build, so route warnings and errors to stderr where the
 * run's log keeps them. */
static void SDLCALL sdl_log_to_stderr(void *user, int category, SDL_LogPriority priority, const char *message)
{
    (void)user;
    fprintf(stderr, "[SDL:%d/%d] %s\n", category, (int)priority, message);
    fflush(stderr);
}

/* ------------------------------------------------------------- profiling */

/* RECOMP_D3D_PROFILE: per-frame cost of each stage, printed once a second. */
enum { PROF_VERTEX, PROF_TEXTURE, PROF_DRAW, PROF_SYNC, PROF_WRITEBACK,
       PROF_PRESENT, PROF_PACE, PROF_EXEC, PROF_COUNT };
static const char *const s_prof_name[PROF_COUNT] = {
    "vertex", "texture", "draw", "cpu-sync", "writeback", "present", "pace", "exec(all)" };
static int64_t s_prof[PROF_COUNT];
static uint64_t s_prof_verts, s_prof_draws, s_prof_passes;
static uint64_t s_prof_kicks, s_prof_hashed, s_prof_probed;
static int s_prof_on = -1;

void nv2a_d3d_prof_add(int slot, int64_t ticks, uint32_t verts)
{
    s_prof[slot] += ticks;
    s_prof_verts += verts;
}

int nv2a_d3d_prof_enabled(void)
{
    if (s_prof_on < 0) s_prof_on = getenv("RECOMP_D3D_PROFILE") != NULL;
    return s_prof_on;
}

static void prof_report(void)
{
    static int64_t last, frames, prev, worst;
    int64_t now = qpc(), freq = qpf();
    int i;
    if (!nv2a_d3d_prof_enabled()) return;
    frames++;
    if (prev && now - prev > worst) worst = now - prev;
    prev = now;
    if (!last) { last = now; return; }
    if (now - last < freq) return;
    fprintf(stderr, "[SDLGPU_PROF] %.1f fps (worst %.1f ms) |",
            frames * (double)freq / (double)(now - last), worst * 1000.0 / (double)freq);
    for (i = 0; i < PROF_COUNT; i++)
        fprintf(stderr, " %s %.2f", s_prof_name[i],
                s_prof[i] * 1000.0 / (double)freq / (double)frames);
    fprintf(stderr, " ms/frame | %llu verts %llu draws %llu passes/frame | qpc_ms=%.3f"
            " | %.1f kicks, textures %.2f MB hashed %.1f probes/frame\n",
            (unsigned long long)(s_prof_verts / frames), (unsigned long long)(s_prof_draws / frames),
            (unsigned long long)(s_prof_passes / frames), now * 1000.0 / freq,
            (double)s_prof_kicks / (double)frames, s_prof_hashed / 1048576.0 / (double)frames,
            (double)s_prof_probed / (double)frames);
    fflush(stderr);
    memset(s_prof, 0, sizeof s_prof);
    s_prof_verts = s_prof_draws = s_prof_passes = 0;
    s_prof_kicks = s_prof_hashed = s_prof_probed = 0;
    frames = 0;
    worst = 0;
    last = now;
}

/* Optional per-flip totals. A flip can submit several command buffers. */
static FILE *s_stall_log;
static int64_t s_acquire_ticks, s_submit_ticks, s_wait_ticks;

static void wait_for_fence(SDL_GPUFence **fence)
{
    int64_t start = s_stall_log ? qpc() : 0;
    SDL_WaitForGPUFences(s_dev, true, fence, 1);
    if (s_stall_log) s_wait_ticks += qpc() - start;
}

static void log_stall(int64_t now, int64_t elapsed, int64_t pace)
{
    double ms = 1000.0 / qpf();
    if (elapsed * ms >= 250.0) {
        SDL_WindowFlags flags = s_window ? SDL_GetWindowFlags(s_window) : 0;
        fprintf(s_stall_log,
                "time_ms=%.0f fullscreen=%d focused=%d minimized=%d frame_ms=%.2f "
                "acquire_ms=%.2f submit_ms=%.2f gpu_wait_ms=%.2f pace_ms=%.2f other_ms=%.2f\n",
                now * ms, !!(flags & SDL_WINDOW_FULLSCREEN), !!(flags & SDL_WINDOW_INPUT_FOCUS),
                !!(flags & SDL_WINDOW_MINIMIZED), elapsed * ms, s_acquire_ticks * ms,
                s_submit_ticks * ms, s_wait_ticks * ms, pace * ms,
                (elapsed - s_acquire_ticks - s_submit_ticks - s_wait_ticks - pace) * ms);
        fflush(s_stall_log);
    }
    s_acquire_ticks = s_submit_ticks = s_wait_ticks = 0;
}

/* RECOMP_FRAME_CSV=<path>: one row per flip, as the D3D11 renderer writes. */
static FILE *s_frame_csv_file;
static int s_frame_csv_tried;
static int64_t s_frame_csv_present, s_frame_csv_present_prev, s_frame_csv_present_interval;

static void frame_csv_init(void)
{
    if (!s_frame_csv_tried) {
        const char *e = getenv("RECOMP_FRAME_CSV");
        const char *path = getenv("RECOMP_STALL_LOG");
        s_frame_csv_tried = 1;
        if (path && *path) {
            s_stall_log = fopen(path, "w");
            if (s_stall_log) {
                const char *video = SDL_GetCurrentVideoDriver();
                const char *gpu = s_dev ? SDL_GetGPUDeviceDriver(s_dev) : NULL;
                fprintf(s_stall_log, "video=%s gpu=%s threshold_ms=250\n",
                        video ? video : "unknown", gpu ? gpu : "unknown");
                fflush(s_stall_log);
            } else {
                perror("RECOMP_STALL_LOG");
            }
        }
        if (e && (s_frame_csv_file = fopen(e, "w")) != NULL) {
            setvbuf(s_frame_csv_file, NULL, _IOFBF, 1 << 16);
            fprintf(s_frame_csv_file, "qpc_ms,frame_ms,pace_ms,present_qpc_ms,present_ms\n");
        }
    }
}

static void frame_csv_present(int64_t now)
{
    s_frame_csv_present_interval = s_frame_csv_present_prev ? now - s_frame_csv_present_prev : 0;
    s_frame_csv_present_prev = s_frame_csv_present = now;
}

static void frame_csv(int64_t pace)
{
    static int64_t prev;
    static unsigned rows;
    int64_t now;
    double ms;
    frame_csv_init();
    now = qpc();
    if (s_stall_log) log_stall(now, prev ? now - prev : 0, pace);
    if (!s_frame_csv_file) { prev = now; return; }
    ms = 1000.0 / (double)qpf();
    if (prev) {
        fprintf(s_frame_csv_file, "%.3f,%.4f,%.4f,", now * ms, (now - prev) * ms, pace * ms);
        if (s_frame_csv_present) {
            fprintf(s_frame_csv_file, "%.3f,", s_frame_csv_present * ms);
            if (s_frame_csv_present_interval)
                fprintf(s_frame_csv_file, "%.4f", s_frame_csv_present_interval * ms);
        } else {
            fputc(',', s_frame_csv_file);
        }
        fputc('\n', s_frame_csv_file);
    }
    if (++rows % 120 == 0) fflush(s_frame_csv_file);
    prev = now;
    s_frame_csv_present = 0;
}

static uint32_t s_frame = 1;
/* Bumped at every pushbuffer kick (see nv2a_d3d11.c). */
static uint32_t s_epoch = 1;

void nv2a_d3d_kick(void)
{
    s_epoch++;
    s_prof_kicks++;
}

/* Internal resolution relative to the guest's (see nv2a_d3d11.c). */
static float s_scale = 1.0f, s_cur_sx = 1.0f, s_cur_sy = 1.0f;
static uint32_t s_aniso = 16;
static int s_world_trilinear = 1;
static int s_texture_cache_reference;

static NvOverlayHooks s_overlay;

void nv2a_d3d_set_overlay_hooks(const NvOverlayHooks *hooks)
{
    memset(&s_overlay, 0, sizeof s_overlay);
    if (hooks) s_overlay = *hooks;
}

static volatile float s_aspect;

/* The window's size in pixels; 0 if there is no window or it is minimised. */
static int client_size(uint32_t *w, uint32_t *h)
{
    int pw = 0, ph = 0;
    SDL_Window *win = xbox_FramebufferSdlWindow();
    if (!win || (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) ||
        !SDL_GetWindowSizeInPixels(win, &pw, &ph) || pw <= 0 || ph <= 0)
        return 0;
    *w = (uint32_t)pw;
    *h = (uint32_t)ph;
    return 1;
}

float nv2a_d3d_display_aspect(void)
{
    float a = s_aspect;
    uint32_t w, h;
    if (a) return a;
    if ((a = env_aspect()) != 0) return s_aspect = a;
    if (client_size(&w, &h)) return s_aspect = clamp_aspect((float)w / (float)h);
    if (SDL_WasInit(SDL_INIT_VIDEO)) {
        /* No window yet (sizing it): the display it will open on. */
        const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        if (m && m->h > 0) return clamp_aspect((float)m->w / (float)m->h);
    }
    return 4.0f / 3.0f;
}

static float widen(void)
{
    return nv2a_d3d_display_aspect() * 3.0f / 4.0f;
}

static int guest_ok(uint32_t va, size_t bytes)
{
    if (va < 0x10000u) return 0;
    if (va < 0x08000000u) return (uint64_t)va + bytes <= 0x08000000u;
    if (va >= CONTIG_BASE && va < CONTIG_BASE + CONTIG_SIZE)
        return (uint64_t)va + bytes <= (uint64_t)CONTIG_BASE + CONTIG_SIZE;
    return 0;
}

static const uint8_t *guest(uint32_t va)
{
    return (const uint8_t *)xbox_GetMemoryOffset() + va;
}

static uint32_t phys(uint32_t va)
{
    return va >= CONTIG_BASE ? va - CONTIG_BASE : va;
}

/* ---------------------------------------------------------------- shaders */

enum { SH_UB_VS, SH_PS_MAIN, SH_PS_MAIN_FLAT, SH_PS_WDEPTH, SH_PS_WDEPTH_FLAT,
       SH_PRESENT_VS, SH_PRESENT_PS, SH_CLEAR_VS, SH_CLEAR_PS, SH_Y16_VS, SH_Y16_PS,
#ifdef XBOXRECOMP_DEPTH_VIEW_SHADER
       SH_Y16D_PS,
#endif
       SH_COUNT };

typedef struct {
    const unsigned char *spirv; size_t spirv_size;
    const unsigned char *dxil; size_t dxil_size;
    const char *entry;
    SDL_GPUShaderStage stage;
    Uint32 samplers, storage_buffers, uniforms;
} ShaderSource;

#define SPIRV(name) name##_spirv, sizeof name##_spirv
static const ShaderSource s_shader_src[SH_COUNT] = {
    [SH_UB_VS] = { SPIRV(ub_vs), DXIL(ub_vs), "ub_vs", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1, 4 },
    [SH_PS_MAIN] = { SPIRV(ps_main), DXIL(ps_main), "ps_main", SDL_GPU_SHADERSTAGE_FRAGMENT, 13, 0, 3 },
    [SH_PS_MAIN_FLAT] = { SPIRV(ps_main_flat), DXIL(ps_main_flat), "ps_main", SDL_GPU_SHADERSTAGE_FRAGMENT, 13, 0, 3 },
    [SH_PS_WDEPTH] = { SPIRV(ps_wdepth), DXIL(ps_wdepth), "ps_wdepth", SDL_GPU_SHADERSTAGE_FRAGMENT, 13, 0, 3 },
    [SH_PS_WDEPTH_FLAT] = { SPIRV(ps_wdepth_flat), DXIL(ps_wdepth_flat), "ps_wdepth", SDL_GPU_SHADERSTAGE_FRAGMENT, 13, 0, 3 },
    [SH_PRESENT_VS] = { SPIRV(present_vs), DXIL(present_vs), "present_vs", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 1 },
    [SH_PRESENT_PS] = { SPIRV(present_ps), DXIL(present_ps), "present_ps", SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 0, 1 },
    [SH_CLEAR_VS] = { SPIRV(clear_vs), DXIL(clear_vs), "clear_vs", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 1 },
    [SH_CLEAR_PS] = { SPIRV(clear_ps), DXIL(clear_ps), "clear_ps", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0, 1 },
    [SH_Y16_VS] = { SPIRV(y16_vs), DXIL(y16_vs), "y16_vs", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 0 },
    [SH_Y16_PS] = { SPIRV(y16_ps), DXIL(y16_ps), "y16_ps", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0, 0 },
#ifdef XBOXRECOMP_DEPTH_VIEW_SHADER
    [SH_Y16D_PS] = { SPIRV(y16d_ps), DXIL(y16d_ps), "y16d_ps", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0, 1 },
#endif
};
static SDL_GPUShader *s_shader[SH_COUNT];

static int create_shaders(void)
{
    SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(s_dev);
    int i;
    for (i = 0; i < SH_COUNT; i++) {
        const ShaderSource *src = &s_shader_src[i];
        SDL_GPUShaderCreateInfo ci;
        memset(&ci, 0, sizeof ci);
        ci.entrypoint = src->entry;
        ci.stage = src->stage;
        ci.num_samplers = src->samplers;
        ci.num_storage_buffers = src->storage_buffers;
        ci.num_uniform_buffers = src->uniforms;
        if ((formats & SDL_GPU_SHADERFORMAT_DXIL) && src->dxil) {
            ci.format = SDL_GPU_SHADERFORMAT_DXIL;
            ci.code = src->dxil;
            ci.code_size = src->dxil_size;
        } else if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
            ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
            ci.code = src->spirv;
            ci.code_size = src->spirv_size;
        } else {
            fprintf(stderr, "[SDLGPU] the GPU driver takes no shader format this build carries\n");
            return 0;
        }
        if (!(s_shader[i] = SDL_CreateGPUShader(s_dev, &ci))) {
            fprintf(stderr, "[SDLGPU] shader %s: %s\n", src->entry, SDL_GetError());
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------- command buffers */

static SDL_GPUCommandBuffer *cmd(void)
{
    if (!s_cmd) {
        s_cmd = SDL_AcquireGPUCommandBuffer(s_dev);
        if (!s_cmd) fail("SDL_AcquireGPUCommandBuffer");
    }
    return s_cmd;
}

/* Vertex and index data for the draws of the open command buffer: appended to
 * mapped transfer buffers, uploaded to the GPU buffers at the same offsets
 * when each batch ends. Both start over (and cycle) with each command buffer. */
#define VB_BYTES (32u << 20)
#define IB_BYTES (16u << 20)
#define UPLOAD_BYTES (64u << 20)
static SDL_GPUBuffer *s_vbuf, *s_ibuf;
static SDL_GPUTransferBuffer *s_vtb, *s_itb, *s_utb;
static _Thread_local uint8_t *s_vmap, *s_imap;
static _Thread_local uint32_t s_vpos, s_ipos, s_upos;
static uint32_t s_vcmd, s_icmd, s_ucmd;     /* command buffer each was last cycled for */

static uint8_t *ring_reserve(SDL_GPUTransferBuffer *tb, uint8_t **map, uint32_t *pos,
                             uint32_t *serial, uint32_t cap, uint32_t bytes)
{
    if (bytes > cap - *pos) return NULL;
    if (!*map) {
        *map = (uint8_t *)SDL_MapGPUTransferBuffer(s_dev, tb, *serial != s_cmd_serial);
        if (!*map) { fail("SDL_MapGPUTransferBuffer"); return NULL; }
        *serial = s_cmd_serial;
    }
    return *map + *pos;
}

/* ------------------------------------------------------------- batches */

/* Of a draw's vertices, some 16 MB a frame with four players: hash_mem waits for a multiplication every 32 bytes,
 * here they run side by side (as in XXH3). Told apart from one frame to the next only, never kept. */
static uint32_t vertex_hash(const uint8_t *p, size_t n)
{
#ifdef SDL_SSE2_INTRINSICS
    __m128i a[4], key = _mm_set_epi32(0x1CAD21F7, 0x2C2B5D4B, (int)0xBE4BA423u, 0x396CFEB8);
    const __m128i step = _mm_set_epi32((int)0x9E3779B1u, (int)0x85EBCA77u, (int)0xC2B2AE3Du, 0x27D4EB2F);
    uint64_t sums[8];
    size_t i, k;
    for (k = 0; k < 4; k++) a[k] = _mm_set1_epi32((int)(0x165667B1u * (k + 1)));
    for (i = 0; i + 64 <= n; i += 64)
        for (k = 0; k < 4; k++) {
            __m128i d = _mm_loadu_si128((const __m128i *)(p + i + k * 16)), x = _mm_xor_si128(d, key);
            a[k] = _mm_add_epi64(a[k], _mm_add_epi64(_mm_shuffle_epi32(d, 0x4E), _mm_mul_epu32(x, _mm_srli_epi64(x, 32))));
            key = _mm_add_epi32(key, step);
        }
    memcpy(sums, a, sizeof sums);
    return (uint32_t)(hash_mem((const uint8_t *)sums, sizeof sums) ^ hash_mem(p + i, n - i));
#else
    return (uint32_t)hash_mem(p, n);
#endif
}

typedef enum { OP_PIPE, OP_VUNI, OP_FUNI, OP_SAMPLERS, OP_DRAWI, OP_DRAW } OpKind;
typedef struct {
    uint8_t kind, slot, pin;   /* pin: lamp flares (see draw_ub, lights_blend) */
    uint8_t still;                  /* its vertices are those of the frame before (draw_ub) */
    uint32_t a, b, c;               /* draw: count, first; uniform: arena offset, size */
    uint32_t vstart, vlen, vcpu;    /* kept frames: a draw's vertex bytes, in the ring and a CPU copy; c their hash */
    SDL_GPUGraphicsPipeline *pipe;
    SDL_GPUViewport vp;
    SDL_Rect sc;
    SDL_FColor blend;
    uint8_t stencil_ref;
} Op;

typedef struct {
    SDL_GPUTexture *color, *depth;
    int color_clear, depth_clear;    /* clear on load: a new target's contents */
    SDL_FColor clear_color;
    Op *ops;
    size_t nops, cap;
    uint8_t *arena;
    size_t arena_len, arena_cap;
    uint32_t v0, v1, i0, i1;         /* vertex/index bytes this batch wrote */
    int open;
} Batch;
static _Thread_local Batch s_b;
/* What the last guest draw set up is still what the open batch ends with (see setup_pipeline). */
static _Thread_local int s_setup_kept;

static void *arena_push(const void *data, size_t bytes, uint32_t *offset)
{
    size_t at = (s_b.arena_len + 15) & ~(size_t)15;
    if (at + bytes > s_b.arena_cap) {
        size_t cap = s_b.arena_cap ? s_b.arena_cap : 1 << 20;
        uint8_t *a;
        while (cap < at + bytes) cap *= 2;
        a = (uint8_t *)realloc(s_b.arena, cap);
        if (!a) return NULL;
        s_b.arena = a;
        s_b.arena_cap = cap;
    }
    if (data) memcpy(s_b.arena + at, data, bytes);
    s_b.arena_len = at + bytes;
    *offset = (uint32_t)at;
    return s_b.arena + at;
}

static Op *op_add(OpKind kind)
{
    Op *o;
    if (s_b.nops == s_b.cap) {
        size_t cap = s_b.cap ? s_b.cap * 2 : 1024;
        Op *ops = (Op *)realloc(s_b.ops, cap * sizeof *ops);
        if (!ops) return NULL;
        s_b.ops = ops;
        s_b.cap = cap;
    }
    o = &s_b.ops[s_b.nops++];
    memset(o, 0, sizeof *o);
    o->kind = (uint8_t)kind;
    if (kind == OP_PIPE || kind == OP_FUNI || kind == OP_SAMPLERS) s_setup_kept = 0;
    return o;
}

/* Uniform data last recorded for each stage and slot in this command buffer:
 * SDL keeps pushed data for the command buffer, so equal data is not pushed
 * again. */
#define UNI_SLOTS 4
static _Thread_local uint8_t *s_last_uni[2][UNI_SLOTS];
static _Thread_local uint32_t s_last_uni_len[2][UNI_SLOTS], s_last_uni_cap[2][UNI_SLOTS];
static _Thread_local uint32_t s_last_uni_cmd;
static int s_vsh_cache_reference;

static int rec_uniform(int fragment, uint32_t slot, const void *data, uint32_t bytes)
{
    Op *o;
    uint32_t off;
    if (s_last_uni_cmd != s_cmd_serial) {
        memset(s_last_uni_len, 0, sizeof s_last_uni_len);
        s_last_uni_cmd = s_cmd_serial;
    }
    if (s_last_uni_len[fragment][slot] == bytes && s_last_uni[fragment][slot] &&
        !memcmp(s_last_uni[fragment][slot], data, bytes))
        return 1;
    if (!arena_push(data, bytes, &off) || !(o = op_add(fragment ? OP_FUNI : OP_VUNI)))
        return 0;
    o->slot = (uint8_t)slot;
    o->a = off;
    o->b = bytes;
    {
        uint8_t *keep = s_last_uni[fragment][slot];
        if (s_last_uni_cap[fragment][slot] < bytes && (keep = (uint8_t *)realloc(keep, bytes)) != NULL) {
            s_last_uni[fragment][slot] = keep;
            s_last_uni_cap[fragment][slot] = bytes;
        }
        if (keep) {
            memcpy(keep, data, bytes);
            s_last_uni_len[fragment][slot] = bytes;
        } else {
            s_last_uni_len[fragment][slot] = 0;
        }
    }
    return 1;
}

/* The NV2A interpreter publishes revisions for these two vertex slots.
 * Skip the byte comparison when neither the command list nor its data changed. */
static void rec_vsh_uniform(uint32_t slot, const void *data, uint32_t bytes, uint32_t version)
{
    typedef struct {
        const void *data;
        uint32_t command, version;
    } VshStamp;
    static VshStamp stamps[2];
    VshStamp *stamp = &stamps[slot - 2];
    if (!s_vsh_cache_reference && stamp->data == data && stamp->command == s_cmd_serial &&
        stamp->version == version && s_last_uni_len[0][slot] == bytes)     /* 0: a kept pass begins (target) */
        return;
    if (rec_uniform(0, slot, data, bytes))
        *stamp = (VshStamp){data, s_cmd_serial, version};
}

static void rec_samplers(const SDL_GPUTextureSamplerBinding *b, uint32_t n)
{
    uint32_t off;
    Op *o;
    if (!arena_push(b, n * sizeof *b, &off) || !(o = op_add(OP_SAMPLERS))) return;
    o->a = off;
    o->b = n;
}

static void submit(SDL_GPUFence **fence);
static void graveyard_empty(void);
static void copy_end(void);

/* Frame interpolation's record of the frame being drawn (see the end of this
 * file): every batch, texture copy and mip generation, in order. */
static SDL_AtomicInt s_interp_on;
static int s_rec_live;
static _Thread_local int s_rec_pause;     /* always set on the image thread */
static _Thread_local int s_show_thread;   /* this is the image thread (show_run) */
static int64_t s_rec_begun;     /* when the frame being kept began (rec_begin) */
/* RECOMP_INTERP_TRACE: textures and buffers the mod makes during play, with the time (ms) and what for. */
#define INTERP_ALLOC(what) do { if (getenv("RECOMP_INTERP_TRACE")) fprintf(stderr, "[INTERP_ALLOC] %.1f %s\n", \
    (double)SDL_GetTicksNS() / 1e6, what); } while (0)
static int rec_on(void) { return s_rec_live && !s_rec_pause; }
/* Interpolation paused until this time (qpc), the next pause's length in seconds, and the steps and flips
 * counted towards the decision (rec_end). */
static int64_t s_interp_off_until;
static int64_t s_tick_qpc, s_step_qpc;  /* the title's step clock (nv2a_sdlgpu_tick_started) */
/* How long after its start a step counts as behind: a step, but no less than one at 30 a second. A 60 Hz step
 * starts a few ms late now and then with nothing to catch up, and stopped the frames in between each time. */
static int64_t step_slack(int64_t step) { return step > qpf() / 30 ? step : qpf() / 30; }
static SDL_SpinLock s_tick_lock;
static int s_interp_backoff = 5, s_win_late, s_win_flips;
static void rec_data(SDL_GPUCopyPass *cp);
static void rec_pass(void);
static void rec_copy(SDL_GPUTexture *dst, uint32_t dst_level, SDL_GPUTexture *src,
                     uint32_t src_level, uint32_t w, uint32_t h);
static void rec_mip_blit(const SDL_GPUBlitInfo *blit);
static void rec_mips(SDL_GPUTexture *tex);
static void rec_invalidate(void);
static uint8_t *rec_reserve_vertices(uint32_t bytes, uint32_t *offset);
static const uint8_t *rec_vertices(uint32_t offset);
static void flush_batch(void);

/* Presenting, write-back and anything else that is not the title's frame goes between these: what the
 * title has drawn so far is ended (and kept) first, and nothing drawn in between is kept. */
static void rec_outside_begin(void)
{
    if (SDL_GetAtomicInt(&s_interp_on)) { copy_end(); flush_batch(); }
    s_rec_pause++;
}

static void rec_outside_end(void)
{
    if (SDL_GetAtomicInt(&s_interp_on)) { copy_end(); flush_batch(); }
    s_rec_pause--;
}

/* End the open batch: upload its vertex/index data, then replay its draws in
 * one render pass. */
static void flush_batch(void)
{
    SDL_GPUCommandBuffer *c;
    SDL_GPUColorTargetInfo ct;
    SDL_GPUDepthStencilTargetInfo dt;
    SDL_GPURenderPass *rp;
    SDL_GPUGraphicsPipeline *pipe = NULL;
    SDL_GPUViewport vp;
    SDL_Rect sc;
    SDL_FColor blend;
    int vp_set = 0, sc_set = 0, blend_set = 0, ref_set = -1, ub = 0;
    size_t i;
    if (!s_b.open) return;
    /* Texture uploads may leave a copy pass open before a target change. */
    copy_end();
    s_b.open = 0;
    s_setup_kept = 0;
    if (!s_b.nops && !s_b.color_clear && !s_b.depth_clear) goto reset;
    if (!(c = cmd())) goto reset;
    if (s_b.v1 > s_b.v0 || s_b.i1 > s_b.i0) {
        SDL_GPUCopyPass *cp;
        if (s_vmap) { SDL_UnmapGPUTransferBuffer(s_dev, s_vtb); s_vmap = NULL; }
        if (s_imap) { SDL_UnmapGPUTransferBuffer(s_dev, s_itb); s_imap = NULL; }
        cp = SDL_BeginGPUCopyPass(c);
        if (s_b.v1 > s_b.v0) {
            SDL_GPUTransferBufferLocation from = { s_vtb, s_b.v0 };
            SDL_GPUBufferRegion to = { s_vbuf, s_b.v0, s_b.v1 - s_b.v0 };
            SDL_UploadToGPUBuffer(cp, &from, &to, s_b.v0 == 0);
        }
        if (s_b.i1 > s_b.i0) {
            SDL_GPUTransferBufferLocation from = { s_itb, s_b.i0 };
            SDL_GPUBufferRegion to = { s_ibuf, s_b.i0, s_b.i1 - s_b.i0 };
            SDL_UploadToGPUBuffer(cp, &from, &to, s_b.i0 == 0);
        }
        if (rec_on()) rec_data(cp);
        SDL_EndGPUCopyPass(cp);
    }
    if (rec_on()) rec_pass();
    memset(&ct, 0, sizeof ct);
    memset(&dt, 0, sizeof dt);
    ct.texture = s_b.color;
    ct.load_op = s_b.color_clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
    ct.clear_color = s_b.clear_color;
    ct.store_op = SDL_GPU_STOREOP_STORE;
    dt.texture = s_b.depth;
    dt.load_op = dt.stencil_load_op = s_b.depth_clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
    dt.store_op = dt.stencil_store_op = SDL_GPU_STOREOP_STORE;
    dt.clear_depth = 1.0f;
    dt.clear_stencil = 0;
    rp = SDL_BeginGPURenderPass(c, s_b.color ? &ct : NULL, s_b.color ? 1 : 0,
                                s_b.depth ? &dt : NULL);
    if (!rp) { fail("SDL_BeginGPURenderPass"); goto reset; }
    s_prof_passes++;
    for (i = 0; i < s_b.nops; i++) {
        const Op *o = &s_b.ops[i];
        switch (o->kind) {
        case OP_PIPE:
            if (o->pipe != pipe) {
                SDL_BindGPUGraphicsPipeline(rp, o->pipe);
                pipe = o->pipe;
            }
            if (o->a && !ub) {   /* the uber vertex shader's data: nothing else in a pass binds buffers */
                ub = 1;
                SDL_GPUBufferBinding ib = { s_ibuf, 0 };
                SDL_BindGPUVertexStorageBuffers(rp, 0, &s_vbuf, 1);
                SDL_BindGPUIndexBuffer(rp, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            }
            break;
        case OP_VUNI:
            SDL_PushGPUVertexUniformData(c, o->slot, s_b.arena + o->a, o->b);
            break;
        case OP_FUNI:
            SDL_PushGPUFragmentUniformData(c, o->slot, s_b.arena + o->a, o->b);
            break;
        case OP_SAMPLERS:
            SDL_BindGPUFragmentSamplers(rp, 0, (const SDL_GPUTextureSamplerBinding *)(s_b.arena + o->a), o->b);
            break;
        case OP_DRAWI:
        case OP_DRAW:
            /* An empty scissor writes nothing (the D3D12 debug layer reports
             * thousands per race): skip the draw, not its state. */
            if (o->sc.w <= 0 || o->sc.h <= 0) break;
            if (!vp_set || memcmp(&vp, &o->vp, sizeof vp)) {
                vp = o->vp; vp_set = 1;
                SDL_SetGPUViewport(rp, &vp);
            }
            if (!sc_set || memcmp(&sc, &o->sc, sizeof sc)) {
                sc = o->sc; sc_set = 1;
                SDL_SetGPUScissor(rp, &sc);
            }
            if (!blend_set || memcmp(&blend, &o->blend, sizeof blend)) {
                blend = o->blend; blend_set = 1;
                SDL_SetGPUBlendConstants(rp, blend);
            }
            if (ref_set != o->stencil_ref) {
                ref_set = o->stencil_ref;
                SDL_SetGPUStencilReference(rp, o->stencil_ref);
            }
            if (o->kind == OP_DRAWI) SDL_DrawGPUIndexedPrimitives(rp, o->a, 1, o->b, 0, 0);
            else SDL_DrawGPUPrimitives(rp, o->a, 1, o->b, 0);
            break;
        }
    }
    SDL_EndGPURenderPass(rp);
reset:
    graveyard_empty();
    s_b.nops = 0;
    s_b.arena_len = 0;
    s_b.color = s_b.depth = NULL;
    s_b.color_clear = s_b.depth_clear = 0;
    s_b.v0 = s_b.v1 = s_vpos;
    s_b.i0 = s_b.i1 = s_ipos;
}

/* Draws from here on go to color/depth (either may be NULL). A target
 * created since it was last drawn starts cleared (*clear is reset). */
static void target(SDL_GPUTexture *color, int *color_clear, SDL_GPUTexture *depth, int *depth_clear)
{
    if (s_b.open && s_b.color == color && s_b.depth == depth &&
        !(color_clear && *color_clear) && !(depth_clear && *depth_clear))
        return;
    flush_batch();
    /* A kept pass is drawn again in another command buffer: it must push every uniform it uses. */
    if (rec_on()) memset(s_last_uni_len, 0, sizeof s_last_uni_len);
    s_b.open = 1;
    s_b.color = color;
    s_b.depth = depth;
    s_b.color_clear = color_clear && *color_clear;
    s_b.depth_clear = depth_clear && *depth_clear;
    memset(&s_b.clear_color, 0, sizeof s_b.clear_color);
    if (color_clear) *color_clear = 0;
    if (depth_clear) *depth_clear = 0;
    s_b.v0 = s_b.v1 = s_vpos;
    s_b.i0 = s_b.i1 = s_ipos;
}

/* Submit the command buffer, optionally fenced; data rings start over. */
static void submit(SDL_GPUFence **fence)
{
    flush_batch();
    if (fence) *fence = NULL;
    if (!s_cmd) return;
    if (s_vmap) { SDL_UnmapGPUTransferBuffer(s_dev, s_vtb); s_vmap = NULL; }
    if (s_imap) { SDL_UnmapGPUTransferBuffer(s_dev, s_itb); s_imap = NULL; }
    int64_t submit_start = s_stall_log ? qpc() : 0;
    RECOMP_PROFILE_BEGIN("SDL GPU submission");
    if (fence) {
        *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(s_cmd);
        /* Submitted, but no fence to wait on: a readback must not map until
         * the GPU is idle. */
        if (!*fence) {
            int64_t idle_start = s_stall_log ? qpc() : 0;
            SDL_WaitForGPUIdle(s_dev);
            if (s_stall_log) {
                s_wait_ticks += qpc() - idle_start;
                s_submit_ticks += idle_start - submit_start;
            }
        }
    } else {
        SDL_SubmitGPUCommandBuffer(s_cmd);
    }
    RECOMP_PROFILE_END();
    if (s_stall_log && (!fence || *fence)) s_submit_ticks += qpc() - submit_start;
    s_cmd = NULL;
    s_cmd_serial++;
    s_vpos = s_ipos = s_upos = 0;
    s_b.v0 = s_b.v1 = s_b.i0 = s_b.i1 = 0;
}

/* --------------------------------------------------------- copy passes */

static _Thread_local SDL_GPUCopyPass *s_copy;

/* A copy pass in order after everything recorded so far. */
static SDL_GPUCopyPass *copy_begin(void)
{
    flush_batch();
    if (!s_copy && cmd()) s_copy = SDL_BeginGPUCopyPass(s_cmd);
    return s_copy;
}

static void copy_end(void)
{
    if (s_copy) { SDL_EndGPUCopyPass(s_copy); s_copy = NULL; }
}

/* Anything that records outside a copy pass ends one first. */
static void outside_copy(void)
{
    copy_end();
}

/* Upload pixels to one level/layer of a texture. */
static int upload_texture_extent(SDL_GPUTexture *t, uint32_t level, uint32_t layer,
                          uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t bytes)
{
    SDL_GPUTransferBuffer *tb = s_utb;
    uint32_t offset;
    uint8_t *p;
    int temp = 0;
    SDL_GPUTextureTransferInfo src;
    SDL_GPUTextureRegion dst;
    if (bytes > UPLOAD_BYTES) {
        SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0 };
        tb = SDL_CreateGPUTransferBuffer(s_dev, &ci);
        if (!tb) { fail("transfer buffer"); return 0; }
        temp = 1;
        offset = 0;
        p = (uint8_t *)SDL_MapGPUTransferBuffer(s_dev, tb, false);
    } else {
        if (bytes > UPLOAD_BYTES - ((s_upos + 255) & ~255u)) {
            copy_end();
            submit(NULL);
        }
        offset = (s_upos + 255) & ~255u;
        p = (uint8_t *)SDL_MapGPUTransferBuffer(s_dev, tb, s_ucmd != s_cmd_serial);
        s_ucmd = s_cmd_serial;
        if (p) p += offset;
        s_upos = offset + bytes;
    }
    if (!p) { fail("SDL_MapGPUTransferBuffer"); if (temp) SDL_ReleaseGPUTransferBuffer(s_dev, tb); return 0; }
    memcpy(p, data, bytes);
    SDL_UnmapGPUTransferBuffer(s_dev, tb);
    if (!copy_begin()) { if (temp) SDL_ReleaseGPUTransferBuffer(s_dev, tb); return 0; }
    memset(&src, 0, sizeof src);
    memset(&dst, 0, sizeof dst);
    src.transfer_buffer = tb;
    src.offset = offset;
    dst.texture = t;
    dst.mip_level = level;
    dst.layer = layer;
    dst.w = w;
    dst.h = h;
    dst.d = depth;
    SDL_UploadToGPUTexture(s_copy, &src, &dst, false);
    if (temp) SDL_ReleaseGPUTransferBuffer(s_dev, tb);   /* released once the GPU is done */
    return 1;
}

static int upload_texture(SDL_GPUTexture *t, uint32_t level, uint32_t layer,
                          uint32_t w, uint32_t h, const void *data, uint32_t bytes)
{
    return upload_texture_extent(t, level, layer, w, h, 1, data, bytes);
}

static void copy_texture(SDL_GPUTexture *dst, uint32_t dst_level, SDL_GPUTexture *src,
                         uint32_t src_level, uint32_t w, uint32_t h)
{
    SDL_GPUTextureLocation a, b;
    if (!copy_begin()) return;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    a.texture = src; a.mip_level = src_level;
    b.texture = dst; b.mip_level = dst_level;
    SDL_CopyGPUTextureToTexture(s_copy, &a, &b, w, h, 1, false);
    if (rec_on()) rec_copy(dst, dst_level, src, src_level, w, h);
}

/* ------------------------------------------- frame interpolation: lifetimes */

/* Frame interpolation (nv2a_d3d_interp_frame, at the end of this file) keeps
 * the last frame's passes and draws them again later, so what they name has
 * to outlive the frame: with it on, released textures and samplers wait a few
 * flips before SDL gets them back. Every texture's description is kept so a
 * stand-in of the same shape can be made for a replayed pass to draw into. */
static uint32_t s_flips;

typedef struct { SDL_GPUTexture *tex; SDL_GPUTextureCreateInfo ci; } TexDesc;
static TexDesc *s_texdesc;
static size_t s_texdesc_n, s_texdesc_cap;

static void texdesc_add(SDL_GPUTexture *t, const SDL_GPUTextureCreateInfo *ci)
{
    if (!t) return;
    if (s_texdesc_n == s_texdesc_cap) {
        size_t cap = s_texdesc_cap ? s_texdesc_cap * 2 : 1024;
        TexDesc *d = (TexDesc *)realloc(s_texdesc, cap * sizeof *d);
        if (!d) return;
        s_texdesc = d;
        s_texdesc_cap = cap;
    }
    s_texdesc[s_texdesc_n].tex = t;
    s_texdesc[s_texdesc_n++].ci = *ci;
}

static const TexDesc *texdesc_find(const SDL_GPUTexture *t)
{
    /* Asked for all 13 samplers of every draw kept for frame interpolation: where each texture was last found,
     * checked before use, as the search alone took 3 ms a frame in a dense street. */
    static uint32_t memo[4096];
    uint32_t *at = &memo[(uint32_t)((uintptr_t)t >> 4) * 2654435761u >> 20];
    size_t i;
    if (*at < s_texdesc_n && s_texdesc[*at].tex == t) return &s_texdesc[*at];
    for (i = s_texdesc_n; i-- > 0;)
        if (s_texdesc[i].tex == t) { *at = (uint32_t)i; return &s_texdesc[i]; }
    return NULL;
}

typedef struct { void *res; uint32_t flip; int sampler; } Dead;
static Dead *s_dead;
static size_t s_dead_n, s_dead_cap;

static void scratch_drop(SDL_GPUTexture *real);

/* A texture's description goes when SDL gets it back: a kept frame may still name it until then. */
static void dead_free(const Dead *d)
{
    size_t i;
    if (d->sampler) { SDL_ReleaseGPUSampler(s_dev, (SDL_GPUSampler *)d->res); return; }
    scratch_drop((SDL_GPUTexture *)d->res);    /* first: its stand-ins are kept by its description */
    for (i = s_texdesc_n; i-- > 0;)
        if (s_texdesc[i].tex == d->res) { s_texdesc[i] = s_texdesc[--s_texdesc_n]; break; }
    SDL_ReleaseGPUTexture(s_dev, (SDL_GPUTexture *)d->res);
}

static void dead_push(void *res, int sampler)
{
    Dead d = { res, s_flips, sampler };
    if (!SDL_GetAtomicInt(&s_interp_on)) { dead_free(&d); return; }
    if (s_dead_n == s_dead_cap) {
        size_t cap = s_dead_cap ? s_dead_cap * 2 : 256;
        Dead *n = (Dead *)realloc(s_dead, cap * sizeof *n);
        if (!n) { dead_free(&d); return; }   /* ponytail: frees early; a replay may still name it. Only when out of memory. */
        s_dead = n;
        s_dead_cap = cap;
    }
    s_dead[s_dead_n++] = d;
}

/* Once a flip: what no kept frame can name any more. The frame shown is at most two flips older than the
 * newest, and one more is being kept. */
static void dead_collect(void)
{
    size_t i, n = 0;
    for (i = 0; i < s_dead_n; i++) {
        if (s_flips - s_dead[i].flip >= 4) dead_free(&s_dead[i]);
        else s_dead[n++] = s_dead[i];
    }
    s_dead_n = n;
}

static void destroy_texture(SDL_GPUTexture *t)
{
    dead_push(t, 0);
}

/* ----------------------------------------------------------- textures */

static SDL_GPUTexture *make_texture(uint32_t w, uint32_t h, uint32_t levels, int cube,
                                    SDL_GPUTextureFormat f, SDL_GPUTextureUsageFlags usage)
{
    SDL_GPUTextureCreateInfo ci;
    SDL_GPUTexture *t;
    memset(&ci, 0, sizeof ci);
    ci.type = cube ? SDL_GPU_TEXTURETYPE_CUBE : SDL_GPU_TEXTURETYPE_2D;
    ci.format = f;
    ci.usage = usage;
    ci.width = w ? w : 1;
    ci.height = h ? h : 1;
    ci.layer_count_or_depth = cube ? 6 : 1;
    ci.num_levels = levels ? levels : 1;
    ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
    t = SDL_CreateGPUTexture(s_dev, &ci);
    if (!t) fail("SDL_CreateGPUTexture");
    texdesc_add(t, &ci);
    return t;
}

static SDL_GPUTexture *make_volume(uint32_t w, uint32_t h, uint32_t d, uint32_t levels)
{
    SDL_GPUTextureCreateInfo ci = {0};
    ci.type = SDL_GPU_TEXTURETYPE_3D;
    ci.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ci.width = w; ci.height = h; ci.layer_count_or_depth = d;
    ci.num_levels = levels; ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
    {
        SDL_GPUTexture *t = SDL_CreateGPUTexture(s_dev, &ci);
        texdesc_add(t, &ci);
        return t;
    }
}

/* Textures released while a batch may still name them wait for its end. */
static _Thread_local SDL_GPUTexture **s_graveyard;
static _Thread_local size_t s_graveyard_n, s_graveyard_cap;

static void release_texture(SDL_GPUTexture **t)
{
    if (!*t) return;
    if (s_b.open && s_b.nops) {
        if (s_graveyard_n == s_graveyard_cap) {
            size_t cap = s_graveyard_cap ? s_graveyard_cap * 2 : 64;
            SDL_GPUTexture **g = (SDL_GPUTexture **)realloc(s_graveyard, cap * sizeof *g);
            if (!g) { flush_batch(); destroy_texture(*t); *t = NULL; return; }
            s_graveyard = g;
            s_graveyard_cap = cap;
        }
        s_graveyard[s_graveyard_n++] = *t;
    } else {
        destroy_texture(*t);
    }
    *t = NULL;
}

/* Samplers evicted from a full cache. The draw being set up may already hold
 * the evicted one (looked up earlier in the same setup_pipeline call), so it
 * lives until the batch that records that draw has been replayed. */
static _Thread_local SDL_GPUSampler **s_samp_graveyard;
static _Thread_local size_t s_samp_graveyard_n, s_samp_graveyard_cap;

static void graveyard_empty(void)
{
    size_t i;
    for (i = 0; i < s_graveyard_n; i++) destroy_texture(s_graveyard[i]);
    s_graveyard_n = 0;
    for (i = 0; i < s_samp_graveyard_n; i++) dead_push(s_samp_graveyard[i], 1);
    s_samp_graveyard_n = 0;
}

/* ------------------------------------------------------------- pipelines */

enum { FMT_NONE, FMT_BGRA8, FMT_RGBA16, FMT_R32F };
static SDL_GPUTextureFormat s_depth_format;

typedef struct {
    uint8_t vs, ps, color, depth, prim, blend_enable, write_mask, cull;
    uint8_t front_ccw, zt, zw, zfunc, st, sfunc, rmask, wmask;
    uint8_t sfail, szfail, szpass, pad;
    uint16_t sf, df, eq, spec;      /* spec: 0, or 1 + the combiner setup its pixel shader is made for (s_spec) */
    int32_t bias;
    float slope;
} PipeKey;

typedef struct { PipeKey key; SDL_GPUGraphicsPipeline *pipe; } PipeSlot;
#define PIPE_SLOTS 4096
static PipeSlot *s_pipes;

static SDL_GPUBlendFactor blend_factor(uint32_t f, int alpha)
{
    switch (f) {
    case 0x0000: return SDL_GPU_BLENDFACTOR_ZERO;
    case 0x0001: return SDL_GPU_BLENDFACTOR_ONE;
    case 0x0300: return alpha ? SDL_GPU_BLENDFACTOR_SRC_ALPHA : SDL_GPU_BLENDFACTOR_SRC_COLOR;
    case 0x0301: return alpha ? SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case 0x0302: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    case 0x0303: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 0x0304: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    case 0x0305: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    case 0x0306: return alpha ? SDL_GPU_BLENDFACTOR_DST_ALPHA : SDL_GPU_BLENDFACTOR_DST_COLOR;
    case 0x0307: return alpha ? SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA : SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
    case 0x0308: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
    case 0x8001: case 0x8003: return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
    case 0x8002: case 0x8004: return SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return SDL_GPU_BLENDFACTOR_ONE;
    }
}

static SDL_GPUBlendOp blend_op(uint32_t e)
{
    switch (e) {
    /* F005/F006: as the D3D11 renderer maps them (see blend_op there). */
    case 0x800A: case 0xF005: return SDL_GPU_BLENDOP_SUBTRACT;
    case 0x800B: case 0xF006: return SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
    case 0x8007: return SDL_GPU_BLENDOP_MIN;
    case 0x8008: return SDL_GPU_BLENDOP_MAX;
    default: return SDL_GPU_BLENDOP_ADD;
    }
}

static SDL_GPUCompareOp cmp(uint32_t f)
{
    switch (f) {
    case 0x200: return SDL_GPU_COMPAREOP_NEVER;
    case 0x201: return SDL_GPU_COMPAREOP_LESS;
    case 0x202: return SDL_GPU_COMPAREOP_EQUAL;
    case 0x203: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    case 0x204: return SDL_GPU_COMPAREOP_GREATER;
    case 0x205: return SDL_GPU_COMPAREOP_NOT_EQUAL;
    case 0x206: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    default: return SDL_GPU_COMPAREOP_ALWAYS;
    }
}

static uint8_t sop_code(uint32_t o)
{
    switch (o) {
    case 0x0000: return 1;   /* zero */
    case 0x1E01: return 2;   /* replace */
    case 0x1E02: return 3;   /* increment, clamp */
    case 0x1E03: return 4;   /* decrement, clamp */
    case 0x150A: return 5;   /* invert */
    case 0x8507: return 6;   /* increment, wrap */
    case 0x8508: return 7;   /* decrement, wrap */
    default: return 0;       /* keep */
    }
}

static SDL_GPUStencilOp sop(uint8_t code)
{
    static const SDL_GPUStencilOp ops[8] = {
        SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_ZERO, SDL_GPU_STENCILOP_REPLACE,
        SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP, SDL_GPU_STENCILOP_DECREMENT_AND_CLAMP,
        SDL_GPU_STENCILOP_INVERT, SDL_GPU_STENCILOP_INCREMENT_AND_WRAP,
        SDL_GPU_STENCILOP_DECREMENT_AND_WRAP };
    return ops[code & 7];
}

static SDL_GPUTextureFormat color_format(uint8_t f)
{
    switch (f) {
    case FMT_BGRA8: return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    case FMT_RGBA16: return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM;
    case FMT_R32F: return SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
    default: return SDL_GPU_TEXTUREFORMAT_INVALID;
    }
}

static void pipe_list_add(const PipeKey *k);

static SDL_GPUGraphicsPipeline *pipe_build(const PipeKey *k, SDL_GPUShader *ps)
{
    SDL_GPUGraphicsPipelineCreateInfo ci;
    SDL_GPUColorTargetDescription ctd;
    SDL_GPUStencilOpState so;
    memset(&ci, 0, sizeof ci);
    memset(&ctd, 0, sizeof ctd);
    ci.vertex_shader = s_shader[k->vs];
    ci.fragment_shader = ps;
    ci.primitive_type = (SDL_GPUPrimitiveType)k->prim;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = k->cull == 1 ? SDL_GPU_CULLMODE_FRONT :
                                    k->cull == 2 ? SDL_GPU_CULLMODE_BACK : SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = k->front_ccw ? SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE
                                                  : SDL_GPU_FRONTFACE_CLOCKWISE;
    ci.rasterizer_state.depth_bias_constant_factor = (float)k->bias;
    ci.rasterizer_state.depth_bias_slope_factor = k->slope;
    ci.rasterizer_state.enable_depth_bias = k->bias != 0 || k->slope != 0.0f;
    ci.rasterizer_state.enable_depth_clip = false;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    ci.depth_stencil_state.enable_depth_test = k->zt != 0;
    ci.depth_stencil_state.enable_depth_write = k->zw != 0;
    ci.depth_stencil_state.compare_op = cmp(0x200 | k->zfunc);
    ci.depth_stencil_state.enable_stencil_test = k->st != 0;
    ci.depth_stencil_state.compare_mask = k->rmask;
    ci.depth_stencil_state.write_mask = k->wmask;
    so.fail_op = sop(k->sfail);
    so.depth_fail_op = sop(k->szfail);
    so.pass_op = sop(k->szpass);
    so.compare_op = cmp(0x200 | k->sfunc);
    ci.depth_stencil_state.front_stencil_state = so;
    ci.depth_stencil_state.back_stencil_state = so;
    if (k->color) {
        ctd.format = color_format(k->color);
        ctd.blend_state.enable_blend = k->blend_enable != 0;
        ctd.blend_state.src_color_blendfactor = blend_factor(k->sf, 0);
        ctd.blend_state.dst_color_blendfactor = blend_factor(k->df, 0);
        ctd.blend_state.src_alpha_blendfactor = blend_factor(k->sf, 1);
        ctd.blend_state.dst_alpha_blendfactor = blend_factor(k->df, 1);
        ctd.blend_state.color_blend_op = ctd.blend_state.alpha_blend_op = blend_op(k->eq);
        ctd.blend_state.enable_color_write_mask = true;
        ctd.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)(k->write_mask & 15);
        ci.target_info.color_target_descriptions = &ctd;
        ci.target_info.num_color_targets = 1;
    }
    ci.target_info.has_depth_stencil_target = k->depth != 0;
    ci.target_info.depth_stencil_format = k->depth ? s_depth_format : SDL_GPU_TEXTUREFORMAT_INVALID;
    return SDL_CreateGPUGraphicsPipeline(s_dev, &ci);
}

static SDL_GPUGraphicsPipeline *pipeline(const PipeKey *k)
{
    uint64_t h = hash_mem((const uint8_t *)k, sizeof *k);
    uint32_t i, n;
    for (n = 0; n < PIPE_SLOTS; n++) {
        PipeSlot *s = &s_pipes[(h + n) & (PIPE_SLOTS - 1)];
        if (s->pipe && !memcmp(&s->key, k, sizeof *k)) return s->pipe;
        if (!s->pipe) break;
    }
    i = (uint32_t)((h + n) & (PIPE_SLOTS - 1));
    if (n == PIPE_SLOTS) {
        /* Full: replace the home slot. A pipeline a recorded draw names stays
         * alive until SDL is done with it (release is deferred by SDL). */
        flush_batch();
        rec_invalidate();        /* a kept frame may name the pipeline */
        i = (uint32_t)(h & (PIPE_SLOTS - 1));
        SDL_ReleaseGPUGraphicsPipeline(s_dev, s_pipes[i].pipe);
        s_pipes[i].pipe = NULL;
    }
    RECOMP_PROFILE_BEGIN("SDL GPU pipeline creation");
    s_pipes[i].pipe = pipe_build(k, s_shader[k->ps]);
    RECOMP_PROFILE_END();
    if (!s_pipes[i].pipe) { fail("SDL_CreateGPUGraphicsPipeline"); return NULL; }
    s_pipes[i].key = *k;
    pipe_list_add(k);
    return s_pipes[i].pipe;
}

static void pipe_key_plain(PipeKey *k, uint8_t vs, uint8_t ps, uint8_t color, uint8_t prim)
{
    memset(k, 0, sizeof *k);
    k->vs = vs; k->ps = ps; k->color = color; k->prim = prim;
    k->write_mask = 15;
    k->zfunc = 7; k->sfunc = 7;
}

/* Pipelines this machine has built, built again before the first frame so a
 * new state combination does not stall a later frame. SDL GPU has no
 * pipeline-cache blob, so the list of keys is what persists. The file is
 * per machine (same rules as the D3D11 shader cache: RECOMP_SHADER_CACHE=0
 * off, RECOMP_SHADER_CACHE_DIR elsewhere) and its header fingerprints the
 * shader table and key layout: any other build's list is discarded, and every
 * loaded key is range-checked before it reaches the driver. */
typedef struct { char magic[4]; uint32_t key_size, depth_format; uint64_t shaders; } PipeListHeader;
static FILE *s_pipe_list;
static int s_pipe_list_loading;

static uint64_t pipe_list_fingerprint(void)
{
    uint64_t h = 1469598103934665603ull;
    int i;
    for (i = 0; i < SH_COUNT; i++) {
        uint64_t v[4] = { (uint64_t)s_shader_src[i].spirv_size, (uint64_t)s_shader_src[i].dxil_size,
                          (uint64_t)s_shader_src[i].stage, hash_mem((const uint8_t *)s_shader_src[i].entry,
                                                                    strlen(s_shader_src[i].entry)) };
        h = (h ^ hash_mem((const uint8_t *)v, sizeof v)) * 1099511628211ull;
    }
    return h ^ (uint64_t)SH_COUNT;
}

static int pipe_list_path(char *path, size_t size)
{
    const char *e = getenv("RECOMP_SHADER_CACHE"), *dir = getenv("RECOMP_SHADER_CACHE_DIR");
    char base[1024];
    if (e && !strcmp(e, "0")) return 0;
    if (dir && *dir) {
        snprintf(base, sizeof base, "%s", dir);
    } else {
#ifdef _WIN32
        const char *root = getenv("LOCALAPPDATA");
        if (!root || !*root) return 0;
        snprintf(base, sizeof base, "%s/xboxrecomp/ShaderCache", root);
#else
        const char *root = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
        if (root && *root) snprintf(base, sizeof base, "%s/xboxrecomp", root);
        else if (home && *home) snprintf(base, sizeof base, "%s/.cache/xboxrecomp", home);
        else return 0;
#endif
    }
    if (!SDL_CreateDirectory(base)) return 0;
    return snprintf(path, size, "%s/sdlgpu-pipelines-%s.bin", base, SDL_GetGPUDeviceDriver(s_dev)) < (int)size;
}

static int pipe_key_valid(const PipeKey *k)
{
    return k->vs < SH_COUNT && k->ps < SH_COUNT &&
        s_shader_src[k->vs].stage == SDL_GPU_SHADERSTAGE_VERTEX &&
        s_shader_src[k->ps].stage == SDL_GPU_SHADERSTAGE_FRAGMENT && s_shader[k->vs] && s_shader[k->ps] &&
        k->color <= FMT_R32F && k->depth <= 1 && k->prim <= SDL_GPU_PRIMITIVETYPE_POINTLIST &&
        k->cull <= 2 && k->front_ccw <= 1 && k->zt <= 1 && k->zw <= 1 && k->st <= 1 &&
        k->zfunc <= 7 && k->sfunc <= 7 && k->sfail <= 7 && k->szfail <= 7 && k->szpass <= 7 &&
        k->blend_enable <= 1 && k->write_mask <= 15 && isfinite(k->slope);
}

/* What the title is known to draw with: a machine that has not built these yet would stop for some 20 ms at each, the
 * first smoke or the first crash of a race. */
static const PipeKey s_pipe_known[] = {
#include "nv2a_pipe_keys.inc"
};
SDL_COMPILE_TIME_ASSERT(pipe_keys, sizeof(PipeKey) == 36);     /* changed: make the list again */

/* Build the listed pipelines, then keep the file open to append new ones. */
static void pipe_list_load(void)
{
    PipeListHeader want, got;
    PipeKey k;
    char path[1100];
    FILE *f;
    unsigned built = 0, rejected = 0, records = 0;
    size_t i;
    uint64_t start = SDL_GetTicksNS();
    if (!pipe_list_path(path, sizeof path)) return;
    memset(&want, 0, sizeof want);
    memcpy(want.magic, "SGPL", 4);
    want.key_size = (uint32_t)sizeof(PipeKey);
    want.depth_format = (uint32_t)s_depth_format;
    want.shaders = pipe_list_fingerprint();
    if ((f = fopen(path, "rb")) != NULL) {
        if (fread(&got, sizeof got, 1, f) == 1 && !memcmp(&got, &want, sizeof want)) {
            s_pipe_list_loading = 1;
            /* Never more than the table holds: a full table would evict. */
            while (records < PIPE_SLOTS / 2 && fread(&k, sizeof k, 1, f) == 1) {
                ++records;
                if (!pipe_key_valid(&k)) { ++rejected; continue; }
                if (pipeline(&k)) ++built;
            }
            s_pipe_list_loading = 0;
            fclose(f);
            s_pipe_list = fopen(path, "ab");
        } else {
            fclose(f);
        }
    }
    if (!s_pipe_list && (s_pipe_list = fopen(path, "wb")) != NULL &&
        fwrite(&want, sizeof want, 1, s_pipe_list) != 1) {
        fclose(s_pipe_list);
        s_pipe_list = NULL;
    }
    for (i = 0; i < SDL_arraysize(s_pipe_known); i++)       /* those it has are found, new ones are saved */
        if (pipe_key_valid(&s_pipe_known[i]) && pipeline(&s_pipe_known[i])) ++built;
    if (built)
        fprintf(stderr, "[SDLGPU] %u saved and known pipelines built in %.0f ms (%u rejected)\n",
                built, (double)(SDL_GetTicksNS() - start) / 1e6, rejected);
}

static void pipe_list_add(const PipeKey *k)
{
    if (!s_pipe_list || s_pipe_list_loading) return;
    if (fwrite(k, sizeof *k, 1, s_pipe_list) == 1) fflush(s_pipe_list);
}

/* ------------------------------------------- pixel shaders for one combiner setup */

/* The combiner shader interprets the title's register combiners for every pixel, and took most of the GPU's
 * time: 4 ms a frame on an RTX 5080 at 1707x960. Its source has a second mode (SPEC in nv2a_combiner.hlsl) where the
 * control words are constants and the interpreter folds away. Each setup the title draws with is compiled so on
 * a thread of its own, and so are the pipelines that use it; until one is ready its draws use the general shader.
 * What was compiled is kept on disk beside the pipeline list and made again in the background at the next start.
 * RECOMP_PS_SPEC=0 turns this off. */
#include "nv2a_combiner_text.inc"
#include <SDL3_shadercross/SDL_shadercross.h>

typedef struct {
    uint32_t c_icw[8], a_icw[8], c_ocw[8], a_ocw[8];
    uint32_t fin0, fin1, rc_control, stage_prog, alpha_func, ps_flags, clip_plane, other_input, dot_map;
    uint32_t variant;                   /* bit 0: flat shading, bit 1: W depth */
    uint32_t tex_info[4][3];
} SpecKey;
typedef struct { SpecKey key; void *code; size_t size; SDL_GPUShader *ps; int failed; } Spec;
typedef struct { PipeKey key; SDL_GPUGraphicsPipeline *pipe; SDL_AtomicInt state; } SpecPipe;   /* 1 asked for, 2 ready, 3 failed */

/* The drawing thread adds entries and never moves or removes one; the worker takes them in the order added and
 * fills in the rest. Full tables leave later setups to the general shader. */
#define SPEC_MAX 2048
#define SPEC_PIPE_MAX 4096
static Spec *s_spec;
static SpecPipe *s_spec_pipe;
static uint16_t s_spec_at[SPEC_MAX * 2], s_spec_pipe_at[SPEC_PIPE_MAX * 2];     /* hash tables of index + 1 */
static uint32_t s_spec_n, s_spec_pipe_n;
static SDL_Semaphore *s_spec_go;
static FILE *s_spec_file;               /* the worker's, once it runs */
static int s_spec_on = -1;

typedef struct { char magic[4]; uint32_t bytes; uint64_t check; } SpecRecord;      /* "SPSH": SpecKey, code; "SPPL": PipeKey, SpecKey */

static uint32_t spec_find(const SpecKey *k, int add)
{
    uint32_t h = (uint32_t)hash_mem((const uint8_t *)k, sizeof *k), i;
    for (;; h++) {
        uint16_t *at = &s_spec_at[h % SDL_arraysize(s_spec_at)];
        if (*at) { if (!memcmp(&s_spec[*at - 1].key, k, sizeof *k)) return *at; continue; }
        if (!add || s_spec_n == SPEC_MAX) return 0;
        i = s_spec_n++;
        s_spec[i].key = *k;
        return *at = (uint16_t)(i + 1);
    }
}

static SpecPipe *spec_pipe_find(const PipeKey *k)
{
    uint32_t h = (uint32_t)hash_mem((const uint8_t *)k, sizeof *k), i;
    for (;; h++) {
        uint16_t *at = &s_spec_pipe_at[h % SDL_arraysize(s_spec_pipe_at)];
        if (*at) { if (!memcmp(&s_spec_pipe[*at - 1].key, k, sizeof *k)) return &s_spec_pipe[*at - 1]; continue; }
        if (s_spec_pipe_n == SPEC_PIPE_MAX) return NULL;
        i = s_spec_pipe_n++;
        s_spec_pipe[i].key = *k;
        SDL_SetAtomicInt(&s_spec_pipe[i].state, 1);
        *at = (uint16_t)(i + 1);
        SDL_SignalSemaphore(s_spec_go);
        return &s_spec_pipe[i];
    }
}

static int spec_dxil(void) { return (SDL_GetGPUShaderFormats(s_dev) & SDL_GPU_SHADERFORMAT_DXIL) != 0; }

static int spec_compile(Spec *s)
{
    const SpecKey *k = &s->key;
    SDL_ShaderCross_HLSL_Info hi;
    char *src;
    size_t cap = sizeof s_combiner_hlsl + 4096, n;
    int i, j;
    if (!(src = (char *)malloc(cap))) return 0;
    n = (size_t)snprintf(src, cap, "#define SDLGPU 1\n#define STAGE_PS 1\n#define SPEC 1\n"
                         "#define NV2A_PAST_FAR 0.99998\n%s#define SPEC_DECL ",   /* as shaders/combiner.hlsl */
                         k->variant & 1 ? "#define FLATQ nointerpolation\n" : "");
#define PUT(...) (n += (size_t)snprintf(src + n, cap - n, __VA_ARGS__))
    for (i = 0; i < 4; i++) {
        static const char *const name[4] = { "c_icw", "a_icw", "c_ocw", "a_ocw" };
        const uint32_t *w = i == 0 ? k->c_icw : i == 1 ? k->a_icw : i == 2 ? k->c_ocw : k->a_ocw;
        PUT("static const uint4 %s[2] = { uint4(%uu,%uu,%uu,%uu), uint4(%uu,%uu,%uu,%uu) };", name[i],
            w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
    PUT("static const uint fin0 = %uu, fin1 = %uu, rc_control = %uu, stage_prog = %uu, alpha_func = %uu, ps_flags = %uu,"
        " clip_plane = %uu, other_input = %uu, dot_map = %uu; static const uint4 tex_info[4] = {", k->fin0, k->fin1,
        k->rc_control, k->stage_prog, k->alpha_func, k->ps_flags, k->clip_plane, k->other_input, k->dot_map);
    for (j = 0; j < 4; j++) PUT("%suint4(%uu,%uu,%uu,0)", j ? "," : "", k->tex_info[j][0], k->tex_info[j][1], k->tex_info[j][2]);
    PUT("};\n%s", s_combiner_hlsl);
#undef PUT
    SDL_zero(hi);
    hi.source = src;
    hi.entrypoint = k->variant & 2 ? "ps_wdepth" : "ps_main";
    hi.shader_stage = SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT;
    if (spec_dxil()) {
        hi.props = SDL_CreateProperties();
        SDL_SetBooleanProperty(hi.props, SDL_SHADERCROSS_PROP_HLSL_SKIP_SPIRV_ROUNDTRIP_BOOLEAN, true);
        s->code = SDL_ShaderCross_CompileDXILFromHLSL(&hi, &s->size);
        SDL_DestroyProperties(hi.props);
    } else {
        s->code = SDL_ShaderCross_CompileSPIRVFromHLSL(&hi, &s->size);
    }
    free(src);
    if (!s->code) fprintf(stderr, "[SDLGPU] combiner shader: %s\n", SDL_GetError());
    return s->code != NULL;
}

static void spec_save(const char *magic, const void *a, size_t an, const void *b, size_t bn)
{
    SpecRecord r;
    if (!s_spec_file) return;
    memcpy(r.magic, magic, 4);
    r.bytes = (uint32_t)(an + bn);
    r.check = hash_mem((const uint8_t *)a, an) ^ hash_mem((const uint8_t *)b, bn) * 3;
    if (fwrite(&r, sizeof r, 1, s_spec_file) != 1 || fwrite(a, an, 1, s_spec_file) != 1 ||
        fwrite(b, bn, 1, s_spec_file) != 1 || fflush(s_spec_file)) { fclose(s_spec_file); s_spec_file = NULL; }
}

static uint32_t s_spec_saved;           /* pipelines that came from the file */

static int SDLCALL spec_run(void *unused)
{
    uint32_t i;
    (void)unused;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    for (i = 0;; i++) {
        SpecPipe *p;
        Spec *s;
        SDL_WaitSemaphore(s_spec_go);
        p = &s_spec_pipe[i];
        s = &s_spec[p->key.spec - 1];
        if (!s->ps && !s->failed) {
            int fresh = !s->code;
            if (s->code || spec_compile(s)) {
                const ShaderSource *of = &s_shader_src[p->key.ps];
                SDL_GPUShaderCreateInfo ci;
                memset(&ci, 0, sizeof ci);
                ci.entrypoint = of->entry;
                ci.stage = of->stage;
                ci.num_samplers = of->samplers;
                ci.num_uniform_buffers = of->uniforms;
                ci.format = spec_dxil() ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
                ci.code = (const Uint8 *)s->code;
                ci.code_size = s->size;
                s->ps = SDL_CreateGPUShader(s_dev, &ci);
                if (s->ps && fresh) spec_save("SPSH", &s->key, sizeof s->key, s->code, s->size);
            }
            s->failed = !s->ps;
        }
        if (s->ps) p->pipe = pipe_build(&p->key, s->ps);
        if (p->pipe && i >= s_spec_saved) spec_save("SPPL", &p->key, sizeof p->key, &s->key, sizeof s->key);
        SDL_SetAtomicInt(&p->state, p->pipe ? 2 : 3);
    }
}

static void spec_load(void)
{
    char path[1100], *dot;
    struct { char magic[4]; uint32_t dxil; uint64_t of; } want, got;
    SpecRecord r;
    FILE *f;
    if (!pipe_list_path(path, sizeof path) || !(dot = strrchr(path, '.'))) return;
    snprintf(dot, sizeof path - (size_t)(dot - path), ".shaders");
    memset(&want, 0, sizeof want);
    memcpy(want.magic, "SPS1", 4);
    want.dxil = (uint32_t)spec_dxil();
    want.of = hash_mem((const uint8_t *)s_combiner_hlsl, sizeof s_combiner_hlsl) ^
              pipe_list_fingerprint() * 3 ^ (uint64_t)s_depth_format << 32 ^ sizeof(SpecKey) << 8 ^ sizeof(PipeKey);
    if ((f = fopen(path, "rb")) != NULL) {
        int same = fread(&got, sizeof got, 1, f) == 1 && !memcmp(&got, &want, sizeof want);
        long good = ftell(f);
        while (same && fread(&r, sizeof r, 1, f) == 1 && r.bytes >= sizeof(SpecKey) && r.bytes < 1u << 20) {
            uint8_t *d = (uint8_t *)malloc(r.bytes);
            size_t an = memcmp(r.magic, "SPSH", 4) ? sizeof(PipeKey) : sizeof(SpecKey);
            uint32_t s;
            if (!d || fread(d, r.bytes, 1, f) != 1 || r.bytes <= an ||
                r.check != (hash_mem(d, an) ^ hash_mem(d + an, r.bytes - an) * 3)) { free(d); break; }
            if (an == sizeof(SpecKey)) {
                if ((s = spec_find((const SpecKey *)d, 1)) && !s_spec[s - 1].code) {
                    s_spec[s - 1].size = r.bytes - an;
                    if ((s_spec[s - 1].code = SDL_malloc(r.bytes - an)) != NULL) memcpy(s_spec[s - 1].code, d + an, r.bytes - an);
                }
            } else if (r.bytes == sizeof(PipeKey) + sizeof(SpecKey)) {
                PipeKey k;
                memcpy(&k, d, sizeof k);
                if (pipe_key_valid(&k) && (k.spec = (uint16_t)spec_find((const SpecKey *)(d + an), 0)) != 0) spec_pipe_find(&k);
            }
            free(d);
            good = ftell(f);
        }
        /* Cut short or damaged: begun again, as nothing after the damage would ever be read. */
        if (same && (fseek(f, 0, SEEK_END) || ftell(f) != good)) same = 0;
        fclose(f);
        if (same) s_spec_file = fopen(path, "ab");
    }
    s_spec_saved = s_spec_pipe_n;
    if (!s_spec_file && (s_spec_file = fopen(path, "wb")) != NULL && fwrite(&want, sizeof want, 1, s_spec_file) != 1) {
        fclose(s_spec_file);
        s_spec_file = NULL;
    }
    fprintf(stderr, "[SDLGPU] %u combiner shaders and %u pipelines from the last run\n", s_spec_n, s_spec_pipe_n);
}

static void spec_init(void)
{
    const char *e = getenv("RECOMP_PS_SPEC");
    SDL_Thread *th = NULL;
    s_spec_on = 0;
    if (e && !strcmp(e, "0")) return;
    s_spec = (Spec *)calloc(SPEC_MAX, sizeof *s_spec);
    s_spec_pipe = (SpecPipe *)calloc(SPEC_PIPE_MAX, sizeof *s_spec_pipe);
    s_spec_go = SDL_CreateSemaphore(0);
    if (!s_spec || !s_spec_pipe || !s_spec_go || !SDL_ShaderCross_Init()) return;
    spec_load();
    if ((th = SDL_CreateThread(spec_run, "shaders", NULL)) != NULL) SDL_DetachThread(th);
    s_spec_on = th != NULL;
}

/* The pipeline for this draw with a pixel shader made for its combiner setup; NULL while there is none. */
static SDL_GPUGraphicsPipeline *spec_pipeline(const PipeKey *general, const PSConsts *pc)
{
    SpecKey s;
    PipeKey k = *general;
    SpecPipe *p;
    uint32_t n, stages = pc->rc_control & 0xFF, clip = 0, dots = 0;
    if (s_spec_on < 0) spec_init();
    if (!s_spec_on) return NULL;
    /* Only what the shader reads: words left over from other draws would make the same shader many times. */
    memset(&s, 0, sizeof s);
    s.ps_flags = pc->ps_flags;
    s.stage_prog = pc->stage_prog;
    if (pc->ps_flags & 1) {
        for (n = 0; n < 8 && n < stages; n++) {
            s.c_icw[n] = pc->c_icw[n]; s.a_icw[n] = pc->a_icw[n];
            s.c_ocw[n] = pc->c_ocw[n]; s.a_ocw[n] = pc->a_ocw[n];
        }
        s.fin0 = pc->fin0; s.fin1 = pc->fin1; s.rc_control = pc->rc_control;
    }
    if (pc->ps_flags & 2) s.alpha_func = pc->alpha_func;
    for (n = 0; n < 4; n++) {
        uint32_t mode = pc->stage_prog >> (n * 5) & 31;
        if (mode == 5) clip = 1;
        if (mode > 5) dots = 1;
        if (mode) memcpy(s.tex_info[n], pc->tex_info[n], sizeof s.tex_info[n]);
    }
    if (clip) s.clip_plane = pc->clip_plane;
    if (dots) { s.other_input = pc->other_input; s.dot_map = pc->dot_map; }
    s.variant = (k.ps == SH_PS_MAIN_FLAT || k.ps == SH_PS_WDEPTH_FLAT ? 1u : 0u) |
                (k.ps == SH_PS_WDEPTH || k.ps == SH_PS_WDEPTH_FLAT ? 2u : 0u);
    if (!(k.spec = (uint16_t)spec_find(&s, 1)) || !(p = spec_pipe_find(&k))) return NULL;
    return SDL_GetAtomicInt(&p->state) == 2 ? p->pipe : NULL;
}

/* ---------------------------------------------------------------- samplers */

typedef Nv2aSamplerSlot SampSlot;
#define SAMP_SLOTS 1024
static SampSlot s_samp[SAMP_SLOTS];
static SDL_GPUSampler *s_linear_clamp, *s_point_clamp;
static SDL_GPUTexture *s_dummy_2d, *s_dummy_cube, *s_dummy_volume;

static SDL_GPUSamplerAddressMode addr_mode(uint32_t m)
{
    switch (m) {
    case 1: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    case 2: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
    default: return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;   /* 4, border: see PSB */
    }
}

static SDL_GPUSampler *sampler(const NvD3DTexture *t, int levels, int reduce,
                               int world_texture, void *const *pinned)
{
    uint32_t minf = (t->filter >> 16) & 0xFF, magf = (t->filter >> 24) & 0xF;
    int bias13 = (int)(t->filter & 0x1FFF);
    uint64_t key;
    uint32_t i;
    size_t slot;
    int found;
    /* Blend adjacent authored mips for bilinear world materials. Keep the
     * guest's LOD range and bias, and leave point/lookup and render-target
     * samplers alone. Use the effective filter in the sampler cache key. */
    if (s_world_trilinear && world_texture && levels > 1 && minf == 4)
        minf = 6;
    if (bias13 & 0x1000) bias13 -= 0x2000;
    key = (uint64_t)minf | ((uint64_t)magf << 8) | ((uint64_t)(bias13 & 0x1FFF) << 12) |
          ((uint64_t)(levels & 15) << 25) | ((uint64_t)(reduce != 0) << 29) |
          ((uint64_t)(t->address & 0xFFFFF) << 31);
    key ^= (uint64_t)((t->control0 >> 6) & 0xFFFFFF) * 0xFF51AFD7ED558CCDull;
    i = (uint32_t)(key ^ (key >> 29) ^ (key >> 47)) * 2654435761u;
    slot = nv2a_sampler_slot(s_samp, SAMP_SLOTS, i & (SAMP_SLOTS - 1), key,
                             pinned, 4, &found);
    if (slot == SAMP_SLOTS) return NULL;
    if (found) return (SDL_GPUSampler *)s_samp[slot].resource;
    if (s_samp[slot].resource) {
        if (s_samp_graveyard_n == s_samp_graveyard_cap) {
            size_t cap = s_samp_graveyard_cap ? s_samp_graveyard_cap * 2 : 16;
            SDL_GPUSampler **g = (SDL_GPUSampler **)realloc(s_samp_graveyard, cap * sizeof *g);
            if (!g) return NULL;        /* the caller falls back to its default sampler */
            s_samp_graveyard = g;
            s_samp_graveyard_cap = cap;
        }
        s_samp_graveyard[s_samp_graveyard_n++] = (SDL_GPUSampler *)s_samp[slot].resource;
    }
    {
        SampSlot *s = &s_samp[slot];
        SDL_GPUSamplerCreateInfo d;
        int min_lin = minf == 2 || minf == 4 || minf == 6;
        int mip_lin = minf == 5 || minf == 6;
        int mag_lin = magf != 1;
        memset(&d, 0, sizeof d);
        d.min_filter = min_lin ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        d.mag_filter = mag_lin ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        d.mipmap_mode = mip_lin ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        d.address_mode_u = addr_mode(t->address & 0xF);
        d.address_mode_v = addr_mode((t->address >> 8) & 0xF);
        d.address_mode_w = addr_mode((t->address >> 16) & 0xF);
        d.enable_anisotropy = min_lin && mag_lin && s_aniso > 1;
        d.max_anisotropy = (float)s_aniso;
        d.mip_lod_bias = (float)bias13 / 256.0f;
        if (minf <= 2 || minf == 7 || levels <= 1) {
            d.min_lod = d.max_lod = 0;
        } else {
            d.min_lod = (float)((t->control0 >> 18) & 0xFFF) / 256.0f;
            d.max_lod = (float)((t->control0 >> 6) & 0xFFF) / 256.0f;
            if (d.max_lod < d.min_lod) d.max_lod = 1000.0f;
        }
        if (reduce) {
            d.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
            d.min_lod = 0;
            d.max_lod = 1000.0f;
        }
        s->resource = SDL_CreateGPUSampler(s_dev, &d);
        s->key = key;
        if (!s->resource) fail("SDL_CreateGPUSampler");
        return (SDL_GPUSampler *)s->resource;
    }
}

/* ------------------------------------------------------------------ init */

static void display_config(int now);

static int surface_copy_later(uint32_t phys, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *dst,
                              uint32_t pitch);

int nv2a_d3d_init(void)
{
    const char *e;
    SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_SPIRV;
    if (s_init_state)
        return s_init_state > 0;
    s_init_state = -1;
    nv2a_d3d_prof_enabled();
    SDL_SetLogPriorities(SDL_LOG_PRIORITY_WARN);
    SDL_SetLogOutputFunction(sdl_log_to_stderr, NULL);
#if defined(_WIN32)
    formats |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
    xbox_FramebufferSdlHints();      /* before video starts: the driver choice */
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { fail("SDL video"); return 0; }
    {
        /* RECOMP_SDL_GPU_DRIVER: vulkan, direct3d12 or metal; else SDL's pick. */
        SDL_PropertiesID p = SDL_CreateProperties();
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN,
                               (formats & SDL_GPU_SHADERFORMAT_DXIL) != 0);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN,
                               getenv("RECOMP_D3D_DEBUG") != NULL);
        SDL_SetBooleanProperty(p, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, false);
        if ((e = getenv("RECOMP_SDL_GPU_DRIVER")) != NULL && *e)
            SDL_SetStringProperty(p, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, e);
        s_dev = SDL_CreateGPUDeviceWithProperties(p);
        SDL_DestroyProperties(p);
    }
    if (!s_dev) { fail("SDL_CreateGPUDevice"); return 0; }
    fprintf(stderr, "[SDLGPU] device: %s\n", SDL_GetGPUDeviceDriver(s_dev));
    if (!create_shaders()) return 0;
    s_pipes = (PipeSlot *)calloc(PIPE_SLOTS, sizeof *s_pipes);
    if (!s_pipes) return 0;
    s_depth_format = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
    if (!SDL_GPUTextureSupportsFormat(s_dev, s_depth_format, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER))
        s_depth_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
    {
        SDL_GPUBufferCreateInfo b;
        SDL_GPUTransferBufferCreateInfo t;
        memset(&b, 0, sizeof b);
        memset(&t, 0, sizeof t);
        b.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        b.size = VB_BYTES;
        s_vbuf = SDL_CreateGPUBuffer(s_dev, &b);
        b.usage = SDL_GPU_BUFFERUSAGE_INDEX;
        b.size = IB_BYTES;
        s_ibuf = SDL_CreateGPUBuffer(s_dev, &b);
        t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        t.size = VB_BYTES;
        s_vtb = SDL_CreateGPUTransferBuffer(s_dev, &t);
        t.size = IB_BYTES;
        s_itb = SDL_CreateGPUTransferBuffer(s_dev, &t);
        t.size = UPLOAD_BYTES;
        s_utb = SDL_CreateGPUTransferBuffer(s_dev, &t);
        if (!s_vbuf || !s_ibuf || !s_vtb || !s_itb || !s_utb) { fail("buffer creation"); return 0; }
    }
    {
        SDL_GPUSamplerCreateInfo d;
        memset(&d, 0, sizeof d);
        d.min_filter = d.mag_filter = SDL_GPU_FILTER_LINEAR;
        d.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        d.address_mode_u = d.address_mode_v = d.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        d.max_lod = 1000.0f;
        s_linear_clamp = SDL_CreateGPUSampler(s_dev, &d);
        d.min_filter = d.mag_filter = SDL_GPU_FILTER_NEAREST;
        d.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        s_point_clamp = SDL_CreateGPUSampler(s_dev, &d);
    }
    {
        static const uint32_t black[6] = { 0xFF000000u, 0xFF000000u, 0xFF000000u,
                                           0xFF000000u, 0xFF000000u, 0xFF000000u };
        int f;
        s_dummy_2d = make_texture(1, 1, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER);
        s_dummy_cube = make_texture(1, 1, 1, 1, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER);
        s_dummy_volume = make_volume(1, 1, 1, 1);
        if (!s_dummy_volume || !s_dummy_2d || !s_dummy_cube || !s_linear_clamp || !s_point_clamp) return 0;
        upload_texture(s_dummy_2d, 0, 0, 1, 1, black, 4);
        upload_texture(s_dummy_volume, 0, 0, 1, 1, black, 4);
        for (f = 0; f < 6; f++) upload_texture(s_dummy_cube, 0, (uint32_t)f, 1, 1, black + f, 4);
        copy_end();
    }
    /* The window: opened on this thread, which presents to it. */
    s_window = fbw_sdl_open(0);
    if (s_window) {
        if (!SDL_ClaimWindowForGPUDevice(s_dev, s_window)) {
            fail("SDL_ClaimWindowForGPUDevice");
            s_window = NULL;
        } else {
            int vsync = getenv("RECOMP_VSYNC") ? atoi(getenv("RECOMP_VSYNC")) : 0;
            SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
            if (!vsync) {
                /* A frame cap already sets the rate: mailbox shows each frame
                 * whole without tearing. Uncapped wants immediate's lowest latency. */
                const SDL_GPUPresentMode capped[2] = { SDL_GPU_PRESENTMODE_MAILBOX, SDL_GPU_PRESENTMODE_IMMEDIATE };
                const SDL_GPUPresentMode uncapped[2] = { SDL_GPU_PRESENTMODE_IMMEDIATE, SDL_GPU_PRESENTMODE_MAILBOX };
                const SDL_GPUPresentMode *order = recomp_frame_limit_from_env() > 0 ? capped : uncapped;
                int k;
                for (k = 0; k < 2; k++)
                    if (SDL_WindowSupportsGPUPresentMode(s_dev, s_window, order[k])) { mode = order[k]; break; }
            }
            SDL_SetGPUSwapchainParameters(s_dev, s_window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
        }
    }
    display_config(1);
    pipe_list_load();
    if ((e = getenv("RECOMP_VSH_CACHE_REFERENCE")) != NULL)
        s_vsh_cache_reference = strcmp(e, "1") == 0;
    if ((e = getenv("RECOMP_TEXTURE_CACHE_REFERENCE")) != NULL)
        s_texture_cache_reference = strcmp(e, "1") == 0;
    if ((e = getenv("RECOMP_WORLD_TRILINEAR")) != NULL)
        s_world_trilinear = strcmp(e, "0") != 0;
    if ((e = getenv("RECOMP_ANISO")) != NULL) s_aniso = (uint32_t)atoi(e);
    if (s_aniso < 1) s_aniso = 1;
    if (s_aniso > 16) s_aniso = 16;
    nv2a_d3d_surface_copy_later = surface_copy_later;
    s_init_state = 1;
    fprintf(stderr, "[SDLGPU] renderer ready: %ux%u internal, display aspect %.3f, %ux AF\n",
            (uint32_t)(GUEST_W * s_scale * widen() + 0.5f), (uint32_t)(GUEST_H * s_scale + 0.5f),
            nv2a_d3d_display_aspect(), s_aniso);
    fflush(stderr);
    return 1;
}

int nv2a_d3d_active(void)
{
    return s_init_state > 0;
}

/* --------------------------------------------------------------- surfaces */

typedef struct {
    uint32_t phys, va, pitch, bpp, w, h, iw, ih;
    uint32_t color_fmt;
    float sx, sy;
    int swizzled;
    SDL_GPUTexture *tex;
    int clear;                      /* contents undefined until drawn */
    uint32_t gen, y16_gen;
    SDL_GPUTexture *y16;
    int y16_clear;
    SDL_GPUTexture *mip;
    uint32_t mip_gen;
    SDL_GPUTexture *chain;
    int chain_levels;
    uint32_t chain_gen[16], chain_alloc[16];
    uint8_t *shadow;
    int gpu_dirty;
    int cpu_present_pending;
    uint32_t synced_frame, used_frame;
    uint32_t compared_frame, steady;    /* last whole compare with guest memory; compares in a row without a CPU write */
    uint64_t probe;                     /* of a steady swizzled target's guest memory (texture_probe) */
    uint32_t seq, allocation;
} Surface;

typedef struct {
    uint32_t phys, iw, ih;
    SDL_GPUTexture *tex;
    int clear;
    SDL_GPUTexture *y16;
    int y16_clear;
    uint32_t zf, w, h;
    uint32_t gen, y16_gen, seq;
    int depth_mode; /* 0 unknown, 1 Z, 2 W: encoding of the last depth writer */
    uint32_t used_frame;
} Depth;

#define MAX_SURFACES 32
#define MAX_DEPTHS 16
static Surface s_surf[MAX_SURFACES];
static Depth s_depth[MAX_DEPTHS];
static _Thread_local Surface *s_cur_rt;
static _Thread_local Depth *s_cur_ds;
static uint32_t s_aa_x = 1, s_aa_y = 1;

#define USAGE_TARGET (SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER)
static void interp_prewarm(SDL_GPUTexture *t);
static int interp_prewarm_step(int calm);
static int s_prewarm_n;   /* render targets whose stand-ins are still to make (interp_prewarm) */

/* Draw columns [u0, u1) of src into columns [x0, x1) of dst (fractions of
 * each width), full height; with a mask, only where the mask is set. */
static int blit_span(SDL_GPUTexture *src, SDL_GPUTexture *mask, SDL_GPUTexture *dst, int *dst_clear,
                     uint32_t dst_w, uint32_t dst_h, float alpha,
                     float x0, float x1, float u0, float u1)
{
    PresentConsts pc;
    PipeKey k;
    SDL_GPUGraphicsPipeline *p;
    SDL_GPUTextureSamplerBinding b[4];
    Op *o;
    memset(&pc, 0, sizeof pc);
    pc.dst_rect[0] = x0 * 2 - 1; pc.dst_rect[1] = 1; pc.dst_rect[2] = x1 * 2 - 1; pc.dst_rect[3] = -1;
    pc.src_uv[0] = u0; pc.src_uv[2] = u1; pc.src_uv[3] = 1;
    pc.src_size[0] = pc.src_size[1] = pc.src_size[2] = pc.src_size[3] = 1;
    pc.force_alpha[0] = alpha;
    pc.ovl_flags[3] = mask ? 1 : 0;
    pipe_key_plain(&k, SH_PRESENT_VS, SH_PRESENT_PS, FMT_BGRA8, SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP);
    if (!(p = pipeline(&k))) return 0;
    target(dst, dst_clear, NULL, NULL);
    if (!(o = op_add(OP_PIPE))) return 0;
    o->pipe = p;
    rec_uniform(0, 0, &pc, sizeof pc);
    rec_uniform(1, 0, &pc, sizeof pc);
    b[0].texture = src; b[0].sampler = s_linear_clamp;
    b[1].texture = mask ? mask : s_dummy_2d; b[1].sampler = s_point_clamp;
    b[2].texture = src; b[2].sampler = s_point_clamp;
    b[3].texture = mask ? mask : s_dummy_2d; b[3].sampler = s_linear_clamp;
    rec_samplers(b, 4);
    if (!(o = op_add(OP_DRAW))) return 0;
    o->a = 4; o->b = 0;
    o->vp.w = (float)dst_w; o->vp.h = (float)dst_h; o->vp.max_depth = 1;
    o->sc.w = (int)dst_w; o->sc.h = (int)dst_h;
    s_cur_rt = NULL;
    s_cur_ds = NULL;
    return 1;
}

static void guest_span(const Surface *s, float *x0, float *x1)
{
    float f = s->sx > s->sy * 1.001f ? s->sy / s->sx : 1.0f;
    *x0 = (1.0f - f) * 0.5f;
    *x1 = (1.0f + f) * 0.5f;
}

/* Guest rows of a surface as BGRA, with the format's fixed alpha. */
static void surface_rows_to_bgra(const Surface *s, const uint8_t *src, uint32_t pitch, uint32_t *out)
{
    int amode = surface_alpha_mode(s->color_fmt);
    uint32_t x, y;
    for (y = 0; y < s->h; y++) {
        const uint8_t *row = src + (size_t)y * pitch;
        uint32_t *dst = out + (size_t)y * s->w;
        if (s->bpp == 4) {
            memcpy(dst, row, (size_t)s->w * 4);
            if (amode >= 0)
                for (x = 0; x < s->w; x++)
                    dst[x] = (dst[x] & 0xFFFFFFu) | (amode ? 0xFF000000u : 0);
        } else if (s->bpp == 2) {
            const uint16_t *p = (const uint16_t *)row;
            for (x = 0; x < s->w; x++) {
                uint32_t v = p[x], r, g, b, a;
                if ((s->color_fmt & 0xF) == 0x3) {
                    r = d3d8_expand_channel((v >> 11) & 31, 5);
                    g = d3d8_expand_channel((v >> 5) & 63, 6);
                    b = d3d8_expand_channel(v & 31, 5);
                } else {
                    r = d3d8_expand_channel((v >> 10) & 31, 5);
                    g = d3d8_expand_channel((v >> 5) & 31, 5);
                    b = d3d8_expand_channel(v & 31, 5);
                }
                a = amode == 0 ? 0 : 255;
                dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else {
            memset(dst, 0, (size_t)s->w * 4);
        }
    }
}

/* Upload textures for guest images, reused while the size holds. */
static SDL_GPUTexture *s_up_tex[2];
static uint32_t s_up_w[2], s_up_h[2];
static uint32_t *s_up_pixels, *s_mask_pixels;
static size_t s_up_cap, s_mask_cap;
static uint8_t *s_swz_rows;
static size_t s_swz_cap;

static SDL_GPUTexture *upload_slot(int k, const uint32_t *pixels, uint32_t w, uint32_t h)
{
    if (!s_up_tex[k] || s_up_w[k] != w || s_up_h[k] != h) {
        release_texture(&s_up_tex[k]);
        s_up_tex[k] = make_texture(w, h, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,
                                   SDL_GPU_TEXTUREUSAGE_SAMPLER);
        if (!s_up_tex[k]) return NULL;
        s_up_w[k] = w; s_up_h[k] = h;
    }
    return upload_texture(s_up_tex[k], 0, 0, w, h, pixels, w * h * 4) ? s_up_tex[k] : NULL;
}

static uint32_t *scratch_pixels(size_t count)
{
    if (count > s_up_cap) {
        free(s_up_pixels);
        s_up_pixels = (uint32_t *)malloc(count * 4);
        s_up_cap = s_up_pixels ? count : 0;
    }
    return s_up_pixels;
}

static const uint8_t *surface_guest_rows(const Surface *s, uint32_t *pitch)
{
    size_t bytes;
    *pitch = s->pitch;
    if (!s->swizzled) return guest(s->va);
    *pitch = s->w * s->bpp;
    bytes = (size_t)*pitch * s->h;
    if (bytes > s_swz_cap) {
        free(s_swz_rows);
        s_swz_rows = (uint8_t *)malloc(bytes);
        s_swz_cap = s_swz_rows ? bytes : 0;
    }
    if (!s_swz_rows) return NULL;
    xbox_unswizzle_rect(s_swz_rows, guest(s->va), s->w, s->h, s->bpp);
    return s_swz_rows;
}

static uint8_t *s_sync_rows;
static size_t s_sync_cap;

/* A target the CPU has not touched for this many frames is compared whole once a frame; the later kicks of
 * the frame compare every eighth row. A picture drawn by the CPU (a loading screen's briefing, a movie) shows
 * up in those at once; a mark less than eight rows high waits for the next frame. */
#define SURFACE_STEADY_FRAMES 60
#define SURFACE_PROBE_ROWS 8

#define TEX_PROBE_MIN 4096u
static uint64_t texture_probe(const uint8_t *p, size_t n);

/* CPU writes to a surface's guest memory, merged over what the GPU drew (see
 * surface_sync_impl in nv2a_d3d11.c). */
static void surface_sync_impl(Surface *s, int force)
{
    uint32_t rowb = s->w * s->bpp, y, x, x0 = 0xFFFFFFFFu, x1 = 0, y0 = 0xFFFFFFFFu, y1 = 0;
    uint32_t pitch;
    size_t bytes = (size_t)rowb * s->h, count = (size_t)s->w * s->h;
    int whole = force || s_texture_cache_reference || s->compared_frame != s_frame || s->steady < SURFACE_STEADY_FRAMES;
    uint32_t *px, *mask;
    const uint8_t *g;
    SDL_GPUTexture *img, *msk = NULL;
    float span0, span1;
    if (!s->bpp || !guest_ok(s->va, (size_t)s->pitch * s->h))
        return;
    if (!force && s->synced_frame == s_epoch)
        return;
    /* A swizzled one is put in rows whole to compare any of it: its later kicks probe it as it lies. */
    if (!whole && s->shadow && s->swizzled && bytes >= TEX_PROBE_MIN && texture_probe(guest(s->va), bytes) == s->probe) {
        s->synced_frame = s_epoch;
        return;
    }
    s->synced_frame = s_epoch - 1;
    g = surface_guest_rows(s, &pitch);
    if (!g) return;
    if (s->shadow) {
        for (y = 0; y < s->h; y += whole ? 1 : SURFACE_PROBE_ROWS)
            if (memcmp(g + (size_t)y * pitch, s->shadow + (size_t)y * rowb, rowb))
                break;
        if (y >= s->h) {
            if (whole && s->compared_frame != s_frame) {
                s->compared_frame = s_frame;
                if (s->steady < SURFACE_STEADY_FRAMES) s->steady++;
                if (s->swizzled && bytes >= TEX_PROBE_MIN) s->probe = texture_probe(guest(s->va), bytes);
            }
            s->synced_frame = s_epoch;
            return;
        }
        s->steady = 0;
    }
    if (bytes > s_sync_cap) {
        uint8_t *rows = (uint8_t *)realloc(s_sync_rows, bytes);
        if (!rows) return;
        s_sync_rows = rows;
        s_sync_cap = bytes;
    }
    for (y = 0; y < s->h; y++)
        memcpy(s_sync_rows + (size_t)y * rowb, g + (size_t)y * pitch, rowb);
    if (s->shadow) {
        if (s_mask_cap < count) {
            uint32_t *pixels = (uint32_t *)realloc(s_mask_pixels, count * 4);
            if (!pixels) return;
            s_mask_pixels = pixels;
            s_mask_cap = count;
        }
        memset(s_mask_pixels, 0, count * 4);
        for (y = 0; y < s->h; y++) {
            const uint8_t *row = s_sync_rows + (size_t)y * rowb;
            const uint8_t *sh = s->shadow + (size_t)y * rowb;
            if (!memcmp(row, sh, rowb)) continue;
            if (y0 == 0xFFFFFFFFu) y0 = y;
            y1 = y;
            mask = s_mask_pixels + (size_t)y * s->w;
            for (x = 0; x < s->w; x++)
                if (memcmp(row + x * s->bpp, sh + x * s->bpp, s->bpp)) {
                    mask[x] = 0xFFFFFFFFu;
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                }
        }
        if (y0 == 0xFFFFFFFFu) { s->synced_frame = s_epoch; return; }
        if (getenv("RECOMP_D3D_TRACE"))
            fprintf(stderr, "[SDLGPU] CPU wrote surface %08X (frame %u) %u,%u-%u,%u of %ux%u pitch %u bpp %u fmt %08X clear %d\n",
                    s->phys, s_frame, x0, y0, x1, y1, s->w, s->h, s->pitch, s->bpp, s->color_fmt, s->clear);
    }
    px = scratch_pixels(count);
    if (!px) return;
    surface_rows_to_bgra(s, s_sync_rows, rowb, px);
    img = upload_slot(0, px, s->w, s->h);
    if (!img) return;
    if (s->shadow) {
        msk = upload_slot(1, s_mask_pixels, s->w, s->h);
        if (!msk) return;
    }
    guest_span(s, &span0, &span1);
    if (!blit_span(img, msk, s->tex, &s->clear, s->iw, s->ih, -1.0f, span0, span1, 0, 1))
        return;
    {
        uint8_t *old_shadow = s->shadow;
        s->shadow = s_sync_rows;
        s_sync_rows = old_shadow;
        s_sync_cap = old_shadow ? bytes : 0;
    }
    s->synced_frame = s_epoch;
    s->gen++;
}

static void surface_sync(Surface *s, int force)
{
    int64_t t0 = s_prof_on > 0 ? qpc() : 0;
    surface_sync_impl(s, force);
    if (s_prof_on > 0) s_prof[PROF_SYNC] += qpc() - t0;
}

static void writeback_drop_surface(Surface *s);

static void surface_release(Surface *s)
{
    writeback_drop_surface(s);
    if (s_cur_rt == s) s_cur_rt = NULL;
    release_texture(&s->tex);
    release_texture(&s->y16);
    release_texture(&s->mip);
    release_texture(&s->chain);
    free(s->shadow);
    memset(s, 0, sizeof *s);
}

static uint32_t s_surf_seq;

static Surface *surface_find(uint32_t p)
{
    Surface *best = NULL;
    int i;
    for (i = 0; i < MAX_SURFACES; i++)
        if (s_surf[i].tex && s_surf[i].phys == p && (!best || s_surf[i].seq > best->seq))
            best = &s_surf[i];
    return best;
}

/* The title renders the cars' reflections into small square textures (swizzled targets, 256 pixels and
 * less) that then cover much of the screen. RECOMP_EFFECT_SCALE=1..4 gives them that
 * many times the detail of the rest, up to 2048 pixels. */
static float effect_scale(uint32_t size)
{
    static float times;
    float most = 2048.0f / size, scale;
    if (!times) {
        const char *e = getenv("RECOMP_EFFECT_SCALE");
        times = e ? (float)atof(e) : 1.0f;
        if (!(times >= 1.0f && times <= 4.0f)) times = 1.0f;
    }
    scale = s_scale * times;
    return scale > most && most >= s_scale ? most : scale;
}

static Surface *surface_get(uint32_t va, uint32_t pitch, uint32_t fmt,
                            uint32_t w, uint32_t h, int swizzled)
{
    uint32_t p = phys(va), bpp = surface_color_bpp(fmt);
    Surface *s = NULL, *victim = NULL;
    int i;
    for (i = 0; i < MAX_SURFACES; i++) {
        Surface *c = &s_surf[i];
        if (c->tex && c->phys == p && c->w >= w && c->h >= h && c->pitch == pitch &&
            c->bpp == bpp && c->swizzled == swizzled) {
            c->color_fmt = fmt;
            c->used_frame = s_frame;
            c->seq = ++s_surf_seq;
            return c;
        }
    }
    for (i = 0; i < MAX_SURFACES && !s; i++)
        if (s_surf[i].tex && s_surf[i].phys == p && s_surf[i].pitch == pitch &&
            s_surf[i].bpp == bpp && s_surf[i].swizzled == swizzled)
            s = &s_surf[i];
    if (s) {
        if (w < s->w && s->pitch == pitch) w = s->w;
        if (h < s->h && s->pitch == pitch) h = s->h;
        victim = s;
    } else {
        for (i = 0; i < MAX_SURFACES && !victim; i++)
            if (!s_surf[i].tex) victim = &s_surf[i];
        if (!victim)
            for (i = 0; i < MAX_SURFACES; i++)
                if (!victim || s_surf[i].used_frame < victim->used_frame)
                    victim = &s_surf[i];
        if (!victim) victim = &s_surf[0];
    }
    surface_release(victim);
    s = victim;
    s->phys = p; s->va = va; s->pitch = pitch; s->bpp = bpp;
    s->w = w; s->h = h; s->color_fmt = fmt; s->swizzled = swizzled;
    s->sy = swizzled ? effect_scale(w > h ? w : h) : s_scale;
    if (swizzled) s->sx = s->sy;
    else s->sx = (w == GUEST_W && h == GUEST_H) ? s_scale * widen() : s_scale;
    s->iw = (uint32_t)(w * s->sx + 0.5f);
    s->ih = (uint32_t)(h * s->sy + 0.5f);
    s->tex = make_texture(s->iw, s->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
    interp_prewarm(s->tex);
    if (!s->tex) { memset(s, 0, sizeof *s); return NULL; }
    s->clear = 1;                   /* cleared to zero by its first pass */
    s->used_frame = s_frame;
    s->seq = s->allocation = ++s_surf_seq;
    s->gen++;
    surface_sync(s, 1);
    if (s->clear) {                 /* nothing drawn: still clear it now */
        target(s->tex, &s->clear, NULL, NULL);
    }
    if (getenv("RECOMP_D3D_TRACE"))
        fprintf(stderr, "[SDLGPU] surface %08X %ux%u pitch %u fmt %X%s\n", p, w, h,
                pitch, fmt & 0xF, swizzled ? " swizzled" : "");
    return s;
}

static void depth_release(Depth *d)
{
    if (s_cur_ds == d) s_cur_ds = NULL;
    release_texture(&d->y16);
    release_texture(&d->tex);
    memset(d, 0, sizeof *d);
}

static Depth *depth_find(uint32_t p)
{
    Depth *best = NULL;
    int i;
    for (i = 0; i < MAX_DEPTHS; i++)
        if (s_depth[i].tex && s_depth[i].phys == p && s_depth[i].zf != 1 &&
            (!best || s_depth[i].seq > best->seq))
            best = &s_depth[i];
    return best;
}

/* A Y16 texture has two texels per Z24S8 pixel. Prefer the newest
 * buffer covering the read over a smaller pass at the same address. */
static Depth *depth_find_texture(uint32_t p, uint32_t width, uint32_t height)
{
    Depth *best = NULL;
    int i;
    for (i = 0; i < MAX_DEPTHS; i++) {
        Depth *d = &s_depth[i];
        if (d->tex && d->phys == p && d->zf != 1 && 2 * d->w >= width && d->h >= height &&
            (!best || d->seq > best->seq))
            best = d;
    }
    return best ? best : depth_find(p);
}

static Depth *depth_get(uint32_t va, uint32_t iw, uint32_t ih)
{
    uint32_t p = phys(va);
    Depth *d, *victim = NULL;
    int i;
    for (i = 0; i < MAX_DEPTHS; i++) {
        d = &s_depth[i];
        if (d->tex && d->phys == p && d->iw == iw && d->ih == ih) {
            d->used_frame = s_frame;
            return d;
        }
    }
    for (i = 0; i < MAX_DEPTHS && !victim; i++)
        if (!s_depth[i].tex) victim = &s_depth[i];
    for (i = 0; i < MAX_DEPTHS; i++)
        if (!victim || s_depth[i].used_frame < victim->used_frame)
            victim = &s_depth[i];
    d = victim;
    depth_release(d);
    d->tex = make_texture(iw, ih, 1, 0, s_depth_format,
                          SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (!d->tex) return NULL;
    d->clear = 1;
    d->phys = p; d->iw = iw; d->ih = ih; d->used_frame = s_frame;
    return d;
}

/* The colour surface and depth buffer a draw or clear writes, made current. */
static int bind_targets(const NvD3DState *st, int want_depth, Surface **out,
                        Depth **dout, uint32_t *gw, uint32_t *gh)
{
    uint32_t fmt = st->surface_format, w, h;
    int swizzled = ((fmt >> 8) & 0xF) == 2;
    Surface *s = NULL;
    Depth *d = NULL;
    uint32_t aa = (fmt >> 12) & 0xF;
    s_aa_x = aa ? 2 : 1;
    s_aa_y = aa == 2 ? 2 : 1;
    if (swizzled) {
        w = 1u << ((fmt >> 16) & 0xF);
        h = 1u << ((fmt >> 24) & 0xF);
        s_aa_x = s_aa_y = 1;
    } else {
        /* The executor's clip is in samples already (surface_apply_clip in nv2a_pb_exec.c). Scaled again here,
         * an anti-aliased target was four times its size: cleared, copied and compared as such, over whatever
         * the title keeps in the memory behind it. */
        w = st->clip_x + st->clip_w;
        h = st->clip_y + st->clip_h;
    }
    if (!w || !h || w > 4096 || h > 4096)
        return 0;
    if (st->color_addr && surface_color_bpp(fmt) &&
        guest_ok(st->color_addr, (size_t)(swizzled ? w * surface_color_bpp(fmt) : st->color_pitch) * h)) {
        s = surface_get(st->color_addr, swizzled ? w * surface_color_bpp(fmt) : st->color_pitch,
                        fmt, w, h, swizzled);
        if (s) surface_sync(s, 0);
    }
    if (want_depth && st->zeta_addr && ((fmt >> 4) & 0xF)) {
        float wx = (w == GUEST_W && h == GUEST_H) ? s_scale * widen() : s_scale;
        uint32_t iw = s ? s->iw : (uint32_t)(w * wx + 0.5f);
        uint32_t ih = s ? s->ih : (uint32_t)(h * s_scale + 0.5f);
        d = depth_get(st->zeta_addr, iw, ih);
    }
    if (!s && !d)
        return 0;
    if (s && d && (d->iw != s->iw || d->ih != s->ih))
        d = NULL;
    if (s) s->gen++;
    if (d) { d->gen++; d->seq = ++s_surf_seq; d->zf = (fmt >> 4) & 0xF; d->w = w; d->h = h; }
    target(s ? s->tex : NULL, s ? &s->clear : NULL, d ? d->tex : NULL, d ? &d->clear : NULL);
    s_cur_rt = s;
    s_cur_ds = d;
    s_cur_sx = s ? s->sx : (float)d->iw / (float)w;
    s_cur_sy = s ? s->sy : (float)d->ih / (float)h;
    *out = s; *dout = d;
    *gw = (s ? s->w : w) / s_aa_x;
    *gh = (s ? s->h : h) / s_aa_y;
    return 1;
}

/* --------------------------------------------------------------- textures */

typedef struct TexEntry {
    uint32_t phys, format, pitch, w, h, palette, palette_len, used;
    uint64_t hash, pal_hash, probe;
    uint32_t checked_frame, steady;    /* frame of the last full hash; full hashes in a row that found no change */
    uint32_t checked_epoch, color, cube, requested_levels;
    int guest_levels;
    size_t bytes, guest_span;
    SDL_GPUTexture *tex;
    struct TexEntry *next;
} TexEntry;

#define TEX_BUCKETS 1024
static TexEntry *s_tex_bucket[TEX_BUCKETS];
static size_t s_tex_bytes, s_tex_count;
#define TEX_BUDGET ((size_t)768 << 20)

static void tex_free(TexEntry *e)
{
    release_texture(&e->tex);
    s_tex_bytes -= e->bytes;
    s_tex_count--;
    free(e);
}

static void tex_evict(void)
{
    while (s_tex_bytes > TEX_BUDGET) {
        TexEntry **best = NULL, **pp;
        int b;
        for (b = 0; b < TEX_BUCKETS; b++)
            for (pp = &s_tex_bucket[b]; *pp; pp = &(*pp)->next)
                if ((*pp)->used != s_frame && (!best || (*pp)->used < (*best)->used))
                    best = pp;
        if (!best) return;
        {
            TexEntry *e = *best;
            *best = e->next;
            tex_free(e);
        }
    }
}

/* Guest DXT blocks already have the BC1/2/3 layout (see nv2a_d3d11.c). */
static SDL_GPUTextureFormat texture_host_format(const NvD3DTexture *t, const TexLayout *L, int hl)
{
    static const SDL_GPUTextureFormat formats[3] = {
        SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM, SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM,
        SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM };
    static int support[2][3], checked[2][3];
    int index, cube = t->cube ? 1 : 0;
    if (tex_volume(t) || L->kind != K_DXT || hl != L->levels || (t->width & 3) || (t->height & 3))
        return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    index = t->color == 0x0C ? 0 : t->color == 0x0E ? 1 : 2;
    if (!checked[cube][index]) {
        support[cube][index] = SDL_GPUTextureSupportsFormat(s_dev, formats[index],
            cube ? SDL_GPU_TEXTURETYPE_CUBE : SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
        checked[cube][index] = 1;
    }
    return support[cube][index] ? formats[index] : SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
}

/* A title kicks the push buffer many times a frame, and every kick may follow a CPU write to a texture.
 * Hashing the whole of each bound texture after each one was the renderer's largest single cost. A texture
 * that has stayed the same for several frames is hashed once a frame; later kicks of that frame compare
 * 8 bytes in every 256. Memory given to another picture fails that at once. What can pass it is a write
 * of a few bytes to a so far constant texture, seen by the next frame's full hash instead.
 * ponytail: sampling. Write-watched guest RAM would be exact and cheaper, but the memory layout maps views. */
#define TEX_STEADY_FRAMES 8

static uint64_t texture_probe(const uint8_t *p, size_t n)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n, v;
    size_t i;
    for (i = 0; i + 8 <= n; i += 256) {
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 31;
    }
    memcpy(&v, p + n - 8, 8);
    return (h ^ v) * 0x100000001B3ull;
}

static unsigned s_later_n;              /* copies queued by surface_copy_later */
static int later_before(const NvD3DTexture *t);
static void later_patch(const NvD3DTexture *t, SDL_GPUTexture *v);

static SDL_GPUTexture *texture_get_impl(const NvD3DTexture *t, int *guest_levels)
{
    TexLayout L;
    uint32_t p = phys(t->addr), pal_p = t->palette;
    uint32_t key = (p >> 7) ^ (t->format * 2654435761u) ^ (t->pitch << 3) ^ t->width;
    TexEntry *e, **head = &s_tex_bucket[key & (TEX_BUCKETS - 1)];
    uint64_t h, ph = 0;
    uint32_t *pal = NULL, *px = NULL;
    SDL_GPUTextureFormat host_format;
    int hl, is_new, native;

    if (guest_levels) *guest_levels = 1;
    for (e = *head; e; e = e->next)
        if (e->phys == p && e->format == t->format && e->pitch == t->pitch &&
            e->w == t->width && e->h == t->height && e->palette == pal_p &&
            e->palette_len == t->palette_len && e->color == t->color &&
            e->cube == t->cube && e->requested_levels == t->levels)
            break;
    /* A successful upload already validated this layout. Check the actual
     * address too, since two guest addresses can share a physical cache key.
     * The first use in every new epoch still checks the complete contents. */
    if (!s_texture_cache_reference && e && e->checked_epoch == s_epoch &&
        guest_ok(t->addr, e->guest_span)) {
        if (guest_levels) *guest_levels = e->guest_levels;
        e->used = s_frame;
        return e->tex;
    }
    if (!tex_layout(t, &L)) return NULL;
    if (guest_levels) *guest_levels = L.levels;
    if (!guest_ok(t->addr, L.total)) {
        texture_refused(t, "span_outside_ram", L.total);
        return NULL;
    }
    if (t->color == 0x0B && (!pal_p || !guest_ok(pal_p, t->palette_len * 4))) {
        texture_refused(t, pal_p ? "palette_outside_ram" : "palette_missing", t->palette_len * 4);
        return NULL;
    }
    if (e && e->checked_epoch == s_epoch) {
        e->used = s_frame;
        return e->tex;
    }
    if (!s_texture_cache_reference && e && e->steady >= TEX_STEADY_FRAMES && e->checked_frame == s_frame &&
        t->color != 0x0B && L.total >= TEX_PROBE_MIN) {
        s_prof_probed++;
        if (texture_probe(guest(t->addr), L.total) == e->probe) {
            e->checked_epoch = s_epoch;
            e->used = s_frame;
            return e->tex;
        }
    }
    h = hash_mem(guest(t->addr), L.total);
    s_prof_hashed += L.total;
    if (t->color == 0x0B && pal_p && guest_ok(pal_p, t->palette_len * 4)) {
        pal = (uint32_t *)guest(pal_p);
        ph = hash_mem((const uint8_t *)pal, t->palette_len * 4);
    }
    if (e && e->hash == h && e->pal_hash == ph) {
        if (e->checked_frame != s_frame && ++e->steady == TEX_STEADY_FRAMES && L.total >= TEX_PROBE_MIN)
            e->probe = texture_probe(guest(t->addr), L.total);
        e->checked_frame = s_frame;
        e->checked_epoch = s_epoch;
        e->used = s_frame;
        return e->tex;
    }
    hl = host_levels(&L, t);
    host_format = texture_host_format(t, &L, hl);
    native = host_format != SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
    if (!native) {
        px = scratch_pixels((size_t)t->width * t->height * L.level_d[0]);
        if (!px) {
            if (e) e->used = s_frame;
            return e ? e->tex : NULL;
        }
    }
    is_new = !e;
    if (!e) {
        e = (TexEntry *)calloc(1, sizeof *e);
        if (!e) return NULL;
        e->tex = tex_volume(t) ? make_volume(t->width, t->height, L.level_d[0], (uint32_t)hl)
                              : make_texture(t->width, t->height, (uint32_t)hl, L.faces == 6, host_format,
                              SDL_GPU_TEXTUREUSAGE_SAMPLER);
        if (!e->tex) { free(e); return NULL; }
        e->phys = p; e->format = t->format; e->pitch = t->pitch;
        e->w = t->width; e->h = t->height; e->palette = pal_p;
        e->palette_len = t->palette_len;
        e->color = t->color; e->cube = t->cube;
        e->requested_levels = t->levels;
        e->guest_levels = L.levels; e->guest_span = L.total;
        {
            uint32_t w = t->width, ht = t->height;
            int lv;
            for (lv = 0; lv < hl; lv++) {
                e->bytes += L.level_d[lv < L.levels ? lv : L.levels - 1] * (native ? (size_t)((w + 3) / 4) * ((ht + 3) / 4) * L.bpp * L.faces
                                   : (size_t)w * ht * 4 * L.faces);
                if (w > 1) w /= 2;
                if (ht > 1) ht /= 2;
            }
        }
    }
    {
        int f, lv;
        for (f = 0; f < L.faces; f++) {
            uint32_t w, hh;
            for (lv = 0; lv < L.levels; lv++) {
                const uint8_t *src = guest(t->addr) + f * L.face_stride + L.level_off[lv];
                if (native) {
                    uint32_t bytes = ((L.level_w[lv] + 3) / 4) * ((L.level_h[lv] + 3) / 4) * (uint32_t)L.bpp;
                    upload_texture(e->tex, (uint32_t)lv, (uint32_t)f, L.level_w[lv], L.level_h[lv], src, bytes);
                } else {
                    decode_level(t, &L, src, lv, pal, px);
                    upload_texture_extent(e->tex, (uint32_t)lv, (uint32_t)f, L.level_w[lv], L.level_h[lv], L.level_d[lv],
                                   px, L.level_w[lv] * L.level_h[lv] * L.level_d[lv] * 4);
                }
            }
            if (hl <= L.levels) continue;
            w = L.level_w[L.levels - 1]; hh = L.level_h[L.levels - 1];
            for (; lv < hl; lv++) {
                halve_bgra(px, w, hh, px);
                if (w > 1) w /= 2;
                if (hh > 1) hh /= 2;
                upload_texture(e->tex, (uint32_t)lv, (uint32_t)f, w, hh, px, w * hh * 4);
            }
        }
    }
    e->hash = h;
    e->pal_hash = ph;
    e->steady = 0;
    e->checked_frame = s_frame;
    e->checked_epoch = s_epoch;
    e->used = s_frame;
    if (is_new) {
        e->next = *head;
        *head = e;
        s_tex_bytes += e->bytes;
        s_tex_count++;
    }
    tex_evict();
    return e->tex;
}

static SDL_GPUTexture *texture_get_with_levels(const NvD3DTexture *t, int *guest_levels)
{
    int64_t t0 = s_prof_on > 0 ? qpc() : 0;
    int patch = s_later_n && later_before(t);
    SDL_GPUTexture *v = texture_get_impl(t, guest_levels);
    if (patch && v) later_patch(t, v);
    if (s_prof_on > 0) s_prof[PROF_TEXTURE] += qpc() - t0;
    return v;
}

/* ------------------------------------------------------------------- draw */

/* Scratch copy for render-to-texture reads of the target being drawn. */
static struct { SDL_GPUTexture *tex; uint32_t w, h, used; } s_feedback[4];

static SDL_GPUTexture *feedback_copy(Surface *s)
{
    /* One per size: passes over targets of different sizes alternate within a frame, and a
     * single copy was destroyed and made again at each change. */
    int i, slot = 0;
    for (i = 0; i < 4; i++) {
        if (s_feedback[i].tex && s_feedback[i].w == s->iw && s_feedback[i].h == s->ih) break;
        if (s_feedback[i].used < s_feedback[slot].used) slot = i;
    }
    if (i < 4) {
        slot = i;
    } else {
        release_texture(&s_feedback[slot].tex);
        s_feedback[slot].tex = make_texture(s->iw, s->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,
                                            SDL_GPU_TEXTUREUSAGE_SAMPLER);
        if (!s_feedback[slot].tex) return NULL;
        s_feedback[slot].w = s->iw; s_feedback[slot].h = s->ih;
    }
    s_feedback[slot].used = s_epoch;
    copy_texture(s_feedback[slot].tex, 0, s->tex, 0, s->iw, s->ih);
    return s_feedback[slot].tex;
}

static int wclip_scissored(const NvD3DState *st)
{
    return !(st->wclip_type & 1) && (st->wclip_mask & ~1u) == 0;
}

static SDL_Rect scissor_rect(const NvD3DState *st, uint32_t gw, uint32_t gh)
{
    SDL_Rect r;
    /* In pixels: the clip counts samples, the window clip and gw/gh do not. */
    uint32_t x0 = st->clip_x / s_aa_x, y0 = st->clip_y / s_aa_y;
    uint32_t x1 = (st->clip_x + st->clip_w) / s_aa_x, y1 = (st->clip_y + st->clip_h) / s_aa_y;
    if (wclip_scissored(st) && (st->wclip_mask & 1)) {
        uint32_t h = st->wclip_h[0], v = st->wclip_v[0];
        if (x0 < (h & 0xFFF)) x0 = h & 0xFFF;
        if (y0 < (v & 0xFFF)) y0 = v & 0xFFF;
        if (x1 > (h >> 16 & 0xFFF) + 1) x1 = (h >> 16 & 0xFFF) + 1;
        if (y1 > (v >> 16 & 0xFFF) + 1) y1 = (v >> 16 & 0xFFF) + 1;
    }
    if (x1 > gw) x1 = gw;
    if (y1 > gh) y1 = gh;
    if (x0 > x1) x0 = x1;
    if (y0 > y1) y0 = y1;
    r.x = (int)(x0 * s_aa_x * s_cur_sx + 0.5f);
    r.y = (int)(y0 * s_aa_y * s_cur_sy + 0.5f);
    r.w = (int)(x1 * s_aa_x * s_cur_sx + 0.5f) - r.x;
    r.h = (int)(y1 * s_aa_y * s_cur_sy + 0.5f) - r.y;
    return r;
}

static uint32_t write_mask(const NvD3DState *st, Surface *s)
{
    uint32_t m = 0, cm = st->color_mask;
    if (cm & 0x00010000u) m |= SDL_GPU_COLORCOMPONENT_R;
    if (cm & 0x00000100u) m |= SDL_GPU_COLORCOMPONENT_G;
    if (cm & 0x00000001u) m |= SDL_GPU_COLORCOMPONENT_B;
    if ((cm & 0x01000000u) && (!s || surface_alpha_mode(s->color_fmt) < 0))
        m |= SDL_GPU_COLORCOMPONENT_A;
    return m;
}

static int s_draw_textured, s_draw_reads_wide;
static uint32_t s_draw_tex_addr;
static int s_draw_bspline;
static int s_draw_pin;

extern const uint32_t (*nv2a_vsh_program(uint32_t *start, uint32_t *version))[4];
extern const float (*nv2a_vsh_constants(uint32_t *version))[4];

static int draw_forces_depth(const NvD3DState *st)
{
    Surface *source;
    if (!s_overlay.force_depth_test) return 0;
    source = surface_find(phys(st->tex[0].addr));
    return s_overlay.force_depth_test(st, source ? source->w : 0, source ? source->h : 0);
}

/* The levels of a swizzled render target found as one chain (see
 * surface_chain in nv2a_d3d11.c). */
static SDL_GPUTexture *surface_chain(Surface *rt, const NvD3DTexture *t, int *levels)
{
    Surface *lv[16];
    uint32_t off = 0, k, n = 0, bpp = rt->bpp;
    for (k = 0; k < t->levels && k < 16; k++) {
        uint32_t w = t->width >> k, h = t->height >> k;
        Surface *c;
        if (!w) w = 1;
        if (!h) h = 1;
        c = k ? surface_find(phys(t->addr) + off) : rt;
        if (!c || !c->swizzled || c->w != w || c->h != h || c->bpp != bpp || c == s_cur_rt)
            break;
        lv[n++] = c;
        off += w * h * bpp;
    }
    if (n < 2) return NULL;
    if (!rt->chain || rt->chain_levels != (int)n) {
        release_texture(&rt->chain);
        rt->chain = make_texture(rt->iw, rt->ih, n, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,
                                 USAGE_TARGET);
        if (!rt->chain) return NULL;
        rt->chain_levels = (int)n;
        memset(rt->chain_alloc, 0, sizeof rt->chain_alloc);
    }
    for (k = 0; k < n; k++) {
        uint32_t dw = rt->iw >> k, dh = rt->ih >> k;
        if (!dw) dw = 1;
        if (!dh) dh = 1;
        surface_sync(lv[k], 0);
        if (rt->chain_alloc[k] == lv[k]->allocation && rt->chain_gen[k] == lv[k]->gen)
            continue;
        if (lv[k]->iw == dw && lv[k]->ih == dh) {
            copy_texture(rt->chain, k, lv[k]->tex, 0, dw, dh);
        } else {
            /* Each guest surface is rounded at its own scale, while host
             * mip extents are truncated from the base. Resample the whole
             * source rather than clipping its last row or column. */
            SDL_GPUBlitInfo blit = {0};
            copy_end();
            flush_batch();
            if (!cmd()) return NULL;
            blit.source = (SDL_GPUBlitRegion){lv[k]->tex, 0, 0, 0, 0, lv[k]->iw, lv[k]->ih};
            blit.destination = (SDL_GPUBlitRegion){rt->chain, k, 0, 0, 0, dw, dh};
            blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
            blit.filter = SDL_GPU_FILTER_LINEAR;
            SDL_BlitGPUTexture(s_cmd, &blit);
            if (rec_on()) rec_mip_blit(&blit);
        }
        rt->chain_alloc[k] = lv[k]->allocation;
        rt->chain_gen[k] = lv[k]->gen;
    }
    *levels = (int)n;
    return rt->chain;
}

/* A mip-mapped copy of a surface for reductions (see surface_mips there). */
static SDL_GPUTexture *surface_mips(Surface *s)
{
    if (!s->mip) {
        uint32_t levels = 1, m = s->iw > s->ih ? s->iw : s->ih;
        while (m > 1) { m >>= 1; levels++; }
        s->mip = make_texture(s->iw, s->ih, levels, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
        interp_prewarm(s->mip);
        if (!s->mip) return NULL;
        s->mip_gen = s->gen - 1;
    }
    if (s->mip_gen != s->gen) {
        copy_texture(s->mip, 0, s->tex, 0, s->iw, s->ih);
        copy_end();
        if (cmd()) SDL_GenerateMipmapsForGPUTexture(s_cmd, s->mip);
        if (rec_on()) rec_mips(s->mip);
        s->mip_gen = s->gen;
    }
    return s->mip;
}

/* A 32-bit surface or a depth buffer read as LU_IMAGE_Y16 (see y16_ps). */
static void y16_draw(SDL_GPUTexture *dst, int *dst_clear, uint32_t w, uint32_t h, int shader,
                     SDL_GPUTexture *src, const float *cc)
{
    PipeKey k;
    SDL_GPUGraphicsPipeline *p;
    SDL_GPUTextureSamplerBinding b = { src, s_point_clamp };
    Op *o;
    pipe_key_plain(&k, SH_Y16_VS, (uint8_t)shader, FMT_RGBA16, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST);
    if (!(p = pipeline(&k))) return;
    *dst_clear = 1;                 /* all of it is drawn over: nothing to load, or for a replay to copy first */
    target(dst, dst_clear, NULL, NULL);
    if (!(o = op_add(OP_PIPE))) return;
    o->pipe = p;
    if (cc) rec_uniform(1, 0, cc, 32);
    rec_samplers(&b, 1);
    if (!(o = op_add(OP_DRAW))) return;
    o->a = 3;
    o->vp.w = (float)w; o->vp.h = (float)h; o->vp.max_depth = 1;
    o->sc.w = (int)w; o->sc.h = (int)h;
    s_cur_rt = NULL;
    s_cur_ds = NULL;
}

static SDL_GPUTexture *surface_y16(Surface *s)
{
    if (!s->y16) {
        s->y16 = make_texture(2 * s->iw, s->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM, USAGE_TARGET);
        interp_prewarm(s->y16);
        if (!s->y16) return NULL;
        s->y16_clear = 1;
        s->y16_gen = s->gen - 1;
    }
    if (s->y16_gen != s->gen) {
        y16_draw(s->y16, &s->y16_clear, 2 * s->iw, s->ih, SH_Y16_PS, s->tex, NULL);
        s->y16_gen = s->gen;
    }
    return s->y16;
}

static SDL_GPUTexture *depth_y16(Depth *d)
{
#ifndef XBOXRECOMP_DEPTH_VIEW_SHADER
    static int noted;
    (void)d;
    if (!noted) { noted=1; fprintf(stderr,"[NV2A] depth texture conversion unavailable; supply a port shader\n"); }
    return NULL;
#else
    if (!d->y16) {
        d->y16 = make_texture(2 * d->iw, d->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM, USAGE_TARGET);
        interp_prewarm(d->y16);
        if (!d->y16) return NULL;
        d->y16_clear = 1;
        d->y16_gen = d->gen - 1;
    }
    if (d->y16_gen != d->gen) {
        float cc[8] = { 0 };
        /* Host texels per guest pixel, for a port-owned conversion shader. */
        cc[2] = d->w ? (float)d->iw / (float)d->w : 0.0f;
        y16_draw(d->y16, &d->y16_clear, 2 * d->iw, d->ih, SH_Y16D_PS, d->tex, cc);
        d->y16_gen = d->gen;
    }
    return d->y16;
#endif
}

typedef struct {
    float tex_border[4][4];
    uint32_t tex_border_uv[4];
} PSBorder;

/* The dynamic state setup_pipeline chose, for the draw that follows it. */
static _Thread_local struct {
    SDL_GPUViewport vp;
    SDL_Rect sc;
    SDL_FColor blend;
    uint8_t ref;
} s_last_draw_state;

static Op *draw_op(OpKind kind, uint32_t count, uint32_t first)
{
    Op *o = op_add(kind);
    if (!o) return NULL;
    o->a = count;
    o->b = first;
    o->vp = s_last_draw_state.vp;
    o->sc = s_last_draw_state.sc;
    o->blend = s_last_draw_state.blend;
    o->stencil_ref = s_last_draw_state.ref;
    return o;
}

/* Everything a draw needs apart from its vertices, recorded into the batch
 * (see setup_pipeline in nv2a_d3d11.c, which this follows step for step). */
static int setup_pipeline(const NvD3DState *st, int topology, Surface **out_s,
                          uint32_t *out_gw, uint32_t *out_gh, uint32_t *out_zmax, int indexed)
{
    Surface *s;
    Depth *d;
    Depth *texture_depth[4] = { 0 };
    uint32_t gw, gh, n, zf;
    PSConsts pc;
    PSBorder pb;
    SDL_GPUTexture *srv[13] = { 0 };
    void *smp[4] = { 0 };
    int cull = 0, bias = 0, flare_depth, wdepth, own = 1;
    /* About half the draws have the state of the one before. What that set up holds while its batch is open and
     * no new push-buffer kick (s_epoch) may have followed a CPU write to a texture. */
    static struct { NvD3DState st; Surface *s; uint32_t epoch, gw, gh, zmax; int topology; } kept;
    if (s_setup_kept && kept.epoch == s_epoch && kept.topology == topology && !memcmp(&kept.st, st, sizeof *st)) {
        *out_s = kept.s; *out_gw = kept.gw; *out_gh = kept.gh; *out_zmax = kept.zmax;
        return 1;
    }
    s_draw_pin = flare_depth = draw_forces_depth(st);
    float slope = 0, bf[4];
    PipeKey k;
    SDL_GPUGraphicsPipeline *pipe;
    Op *o;
    (void)indexed;
    s_draw_textured = s_draw_reads_wide = 0;
    s_draw_tex_addr = 0;
    s_draw_bspline = 0;

    {
        static int init;
        static long skip_cmask = -1, skip_sf = -1;
        if (!init) {
            const char *e;
            init = 1;
            if ((e = getenv("RECOMP_D3D_SKIP_CMASK")) != NULL) skip_cmask = strtol(e, NULL, 16);
            if ((e = getenv("RECOMP_D3D_SKIP_SFACTOR")) != NULL) skip_sf = strtol(e, NULL, 16);
        }
        if ((skip_cmask >= 0 && st->color_mask == (uint32_t)skip_cmask) ||
            (skip_sf >= 0 && st->blend_enable && st->blend_sfactor == (uint32_t)skip_sf))
            return 0;
    }
    if (st->cull_enable)
        cull = st->cull_face == 0x404 ? 1 : st->cull_face == 0x405 ? 2 : 3;
    if (cull == 3 && topology == NV_D3D_TRIANGLES)
        return 0;
    for (n = 0; n < 4; n++) {
        const NvD3DTexture *t = &st->tex[n];
        Surface *rt;
        Depth *zt;
        if (t->color != 0x35 || t->cube || !t->addr) continue;
        if ((zt = depth_find_texture(phys(t->addr), t->width, t->height)) != NULL) {
            if (!depth_y16(zt)) return 0;
            /* bind_targets changes recency; sample the view converted here. */
            texture_depth[n] = zt;
            own = 0;
            continue;
        }
        rt = surface_find(phys(t->addr));
        if (rt && rt->bpp == 4) { surface_sync(rt, 0); surface_y16(rt); }
    }
    if (!bind_targets(st, st->depth_test || st->stencil_test || flare_depth, &s, &d, &gw, &gh))
        return 0;
    zf = (st->surface_format >> 4) & 0xF;
    if (d && st->depth_test && st->depth_mask)
        d->depth_mode = st->z_perspective ? 2 : 1;
    /* A flare disables depth itself; forcing a test must retain the scene
     * buffer's Z/W encoding even if its native draw changed CONTROL0. */
    wdepth = flare_depth && d && d->depth_mode ? d->depth_mode == 2 : st->z_perspective;
    if (s && write_mask(st, s)) s->gpu_dirty = 1;

    Depth *depth0 = NULL;
    memset(&pc, 0, sizeof pc);
    memset(&pb, 0, sizeof pb);
    for (n = 0; n < 4; n++) {
        const NvD3DTexture *t = &st->tex[n];
        uint32_t mode = (st->rc.stage_program >> (n * 5)) & 31;
        SDL_GPUTexture *view = NULL;
        Surface *rt;
        Depth *zt;
        int kind = K_SWZ, levels = 1, reduce = 0;
        pc.tex_scale[n][0] = pc.tex_scale[n][1] = 1.0f;
        pc.tex_scale[n][2] = pc.tex_scale[n][3] = 1.0f;
        if (!st->rc_seen && n == 0)
            mode = (st->tex_used & 1) ? 1 : 0;
        if (!mode_needs_texture(mode) || !t->addr || !t->width || !t->height)
            continue;
        tex_format(t->color, &kind);
        rt = !tex_volume(t) && !t->cube && kind != K_DXT && t->color != 0x0B ? surface_find(phys(t->addr)) : NULL;
        s_draw_textured = 1;
        if (!s_draw_tex_addr) s_draw_tex_addr = t->addr;
        if (rt && rt->sx > rt->sy * 1.001f) s_draw_reads_wide = 1;
        zt = texture_depth[n];
        if (n == 0 && zt && zt->y16) depth0 = zt;
        if (zt && zt->y16) {
            view = zt->y16;
            pc.tex_scale[n][0] = 1.0f / (float)(2 * zt->w);
            pc.tex_scale[n][1] = 1.0f / (float)zt->h;
        } else if (rt) {
            surface_sync(rt, 0);
            if (rt == s) own = 0;
            view = rt == s ? feedback_copy(rt) : rt->tex;
            if (t->color == 0x35 && rt->bpp == 4 && rt->y16) {
                view = rt->y16;
                pc.tex_scale[n][0] = 1.0f / (float)(2 * rt->w);
                pc.tex_scale[n][1] = 1.0f / (float)rt->h;
            } else if (kind == K_LIN) {
                pc.tex_scale[n][0] = 1.0f / (float)rt->w;
                pc.tex_scale[n][1] = 1.0f / (float)rt->h;
                if (s && s != rt && s->iw < rt->iw && s->ih < rt->ih) {
                    SDL_GPUTexture *m = surface_mips(rt);
                    if (m) { view = m; reduce = 1; }
                }
            } else {
                pc.tex_scale[n][0] = (float)t->width / (float)rt->w;
                pc.tex_scale[n][1] = (float)t->height / (float)rt->h;
                if (t->levels > 1 && rt->swizzled && rt != s_cur_rt) {
                    SDL_GPUTexture *c = surface_chain(rt, t, &levels);
                    if (c) view = c;
                }
            }
        } else {
            view = texture_get_with_levels(t, &levels);
            if (kind == K_LIN) {
                pc.tex_scale[n][0] = 1.0f / (float)t->width;
                pc.tex_scale[n][1] = 1.0f / (float)t->height;
            }
        }
        if (kind == K_LIN) {
            pc.tex_scale[n][2] = pc.tex_scale[n][0];
            pc.tex_scale[n][3] = pc.tex_scale[n][1];
        } else {
            pc.tex_scale[n][2] = pc.tex_scale[n][3] = 1.0f;
        }
        if (!view) continue;
        if (tex_volume(t)) srv[9 + n] = view;
        else if (t->cube && !rt) srv[4 + n] = view; else srv[n] = view;
        int world_texture = !rt && !zt && kind != K_LIN && !tex_volume(t) &&
                            wdepth && st->depth_test && st->depth_mask;
        smp[n] = sampler(t, levels, reduce, world_texture, smp);
        if (n == 0 && !t->cube && !tex_volume(t) && s_overlay.cubic_filter_0 &&
            s_overlay.cubic_filter_0(st, rt != NULL, (uint32_t)levels))
            s_draw_bspline = 1;
        pc.tex_info[n][0] = (t->control0 >> 2) & 1;
        pc.tex_info[n][1] = (t->filter >> 28) | (tex_volume(t) ? 256u : 0u);
        if (rt && kind == K_LIN && t->color != 0x35 && (rt->iw > rt->w || rt->ih > rt->h)) {
            unsigned mag = (t->filter >> 24) & 15u;
            unsigned min = (t->filter >> 16) & 255u;
            if (mag == 1 && min != 2 && min != 4 && min != 6) pc.tex_info[n][2] = 1;
            /* Constant linear clamp taps need the same guest-sized footprint. */
            if (mag == 2 && (t->address & 0xF) == 3 && ((t->address >> 8) & 0xF) == 3)
                pc.tex_info[n][2] = 2;
        }
        memcpy(pc.bump_mat[n], t->bump_mat, sizeof pc.bump_mat[n]);
        pc.bump_lum[n][0] = t->bump_scale;
        pc.bump_lum[n][1] = t->bump_offset;
        /* Border addressing, done in the shader here (PSB). */
        pb.tex_border_uv[n] = ((t->address & 0xF) == 4 ? 1u : 0u) |
                              (((t->address >> 8) & 0xF) == 4 ? 2u : 0u) |
                              (((t->address >> 16) & 0xF) == 4 ? 4u : 0u);
        unpack4(t->border, pb.tex_border[n]);
    }
    for (n = 0; n < 4; n++)
        if (!smp[n]) smp[n] = s_linear_clamp;

    /* A sampled surface's CPU upload or a copy ended this draw's batch;
     * make its targets current again. */
    if (!(s_b.open && s_b.color == (s ? s->tex : NULL) && s_b.depth == (d ? d->tex : NULL)) &&
        !bind_targets(st, st->depth_test || st->stencil_test || flare_depth, &s, &d, &gw, &gh))
        return 0;

    for (n = 0; n < 8; n++) {
        pc.c_icw[n] = st->rc.color_icw[n];
        pc.a_icw[n] = st->rc.alpha_icw[n];
        pc.c_ocw[n] = st->rc.color_ocw[n];
        pc.a_ocw[n] = st->rc.alpha_ocw[n];
        unpack4(st->rc.factor0[n], pc.cf0[n]);
        unpack4(st->rc.factor1[n], pc.cf1[n]);
    }
    unpack4(st->rc.final_c0, pc.fin_c0);
    unpack4(st->rc.final_c1, pc.fin_c1);
    pc.fin0 = st->rc.final0;
    pc.fin1 = st->rc.final1;
    pc.rc_control = st->rc.control;
    pc.stage_prog = st->rc_seen ? st->rc.stage_program : (st->tex_used & 1);
    pc.alpha_func = st->alpha_func;
    pc.alpha_ref = st->alpha_ref;
    pc.ps_flags = (st->rc_seen ? 1u : 0u) | (st->alpha_test ? 2u : 0u) | (s_draw_bspline ? 4u : 0u);
    /* The light volumes' read of scene depth (see ps_flags 0x1000 in the combiner shader): a plain tap of a depth view
     * for stage 0, then the dot-product stages that turn it into a light direction (Light/LightDraw.psh). */
    {
        uint32_t sp = st->rc_seen ? st->rc.stage_program : 0;
        uint32_t m1 = (sp >> 5) & 31, m2 = (sp >> 10) & 31, m3 = (sp >> 15) & 31;
        if (depth0 && s && s->iw == depth0->iw && s->ih == depth0->ih && ((sp & 31) == 1 || (sp & 31) == 2) &&
            (m1 == 10 || m1 == 17) && (m2 == 10 || m2 == 17) && (m3 == 13 || m3 == 14) &&
            !getenv("RECOMP_LIGHT_TAP_LEGACY")) {
            pc.ps_flags |= 0x1000u;
            pc.zp0[2] = s_cur_sx;
        }
    }
    pc.clip_plane = st->clip_plane_mode;
    pc.other_input = st->other_stage_input;
    pc.dot_map = st->dot_rgb_mapping;
    pc.fog_color[0] = (st->fog_color & 0xFF) / 255.0f;
    pc.fog_color[1] = ((st->fog_color >> 8) & 0xFF) / 255.0f;
    pc.fog_color[2] = ((st->fog_color >> 16) & 0xFF) / 255.0f;
    pc.fog_color[3] = (st->fog_color >> 24) / 255.0f;
    if (wdepth && d) {
        uint32_t zm = zf == 1 ? 0xFFFFu : 0xFFFFFFu;
        if (st->poly_offset_fill) {
            pc.zp0[0] = st->poly_offset_factor;
            pc.zp0[1] = st->poly_offset_units;
        }
        pc.zp0[2] = s_cur_sx;
        pc.zp0[3] = s_cur_sy;
        pc.zp1[0] = 1.0f / ((float)zm + 1.0f);
        pc.zp1[1] = (float)zm;
    }
    if (!wclip_scissored(st)) {
        int w;
        pc.wclip_mode = st->wclip_type & 1 ? 2u : 1u;
        for (w = 0; w < 8; w++) {
            uint32_t h = st->wclip_h[w], v = st->wclip_v[w];
            if (!(st->wclip_mask >> w & 1)) continue;
            pc.wclip[w][0] = (float)(h & 0xFFF) * s_aa_x * s_cur_sx;
            pc.wclip[w][1] = (float)(v & 0xFFF) * s_aa_y * s_cur_sy;
            pc.wclip[w][2] = (float)((h >> 16 & 0xFFF) + 1) * s_aa_x * s_cur_sx;
            pc.wclip[w][3] = (float)((v >> 16 & 0xFFF) + 1) * s_aa_y * s_cur_sy;
        }
    }
    /* Texture reads can end the batch. */
    if (!(s_b.open && s_b.color == (s ? s->tex : NULL) && s_b.depth == (d ? d->tex : NULL)) &&
        !bind_targets(st, st->depth_test || st->stencil_test || flare_depth, &s, &d, &gw, &gh))
        return 0;

    if (st->poly_offset_fill && !(wdepth && d)) {
        bias = (int)st->poly_offset_units;
        slope = st->poly_offset_factor * s_cur_sy;
    }
    memset(&k, 0, sizeof k);
    {
        uint32_t v = (st->flat_shade ? 1u : 0u) | (wdepth && d ? 2u : 0u);
        static const uint8_t ps[4] = { SH_PS_MAIN, SH_PS_MAIN_FLAT, SH_PS_WDEPTH, SH_PS_WDEPTH_FLAT };
        k.vs = SH_UB_VS;
        k.ps = ps[v];
    }
    k.color = s ? FMT_BGRA8 : FMT_NONE;
    k.depth = d ? 1 : 0;
    k.prim = (uint8_t)(topology == NV_D3D_LINES ? SDL_GPU_PRIMITIVETYPE_LINELIST :
                       topology == NV_D3D_POINTS ? SDL_GPU_PRIMITIVETYPE_POINTLIST :
                       SDL_GPU_PRIMITIVETYPE_TRIANGLELIST);
    k.blend_enable = st->blend_enable ? 1 : 0;
    k.sf = (uint16_t)st->blend_sfactor;
    k.df = (uint16_t)st->blend_dfactor;
    k.eq = (uint16_t)st->blend_equation;
    k.write_mask = (uint8_t)(s ? write_mask(st, s) : 0);
    k.cull = (uint8_t)(cull == 3 ? 0 : cull);
    k.front_ccw = st->front_face == 0x901;
    k.bias = bias;
    k.slope = slope;
    if (d) {
        k.zt = (st->depth_test || flare_depth) ? 1 : 0;
        k.zfunc = (uint8_t)((flare_depth ? 0x203u : st->depth_func) & 7);
        k.zw = flare_depth ? 0 : (st->depth_mask ? 1 : 0);
        k.st = st->stencil_test ? 1 : 0;
        k.sfunc = (uint8_t)(st->stencil_func & 7);
        k.rmask = (uint8_t)st->stencil_func_mask;
        k.wmask = (uint8_t)st->stencil_write_mask;
        k.sfail = sop_code(st->stencil_fail);
        k.szfail = sop_code(st->stencil_zfail);
        k.szpass = sop_code(st->stencil_zpass);
    } else {
        k.zfunc = 7; k.sfunc = 7;
    }
    if (!(pipe = spec_pipeline(&k, &pc)) && !(pipe = pipeline(&k))) return 0;
    if ((st->blend_sfactor | st->blend_dfactor) & 0x8000) {
        float c[4];
        unpack4(st->blend_color, c);
        if (st->blend_sfactor == 0x8003 || st->blend_sfactor == 0x8004 ||
            st->blend_dfactor == 0x8003 || st->blend_dfactor == 0x8004)
            bf[0] = bf[1] = bf[2] = bf[3] = c[3];
        else
            memcpy(bf, c, sizeof bf);
    } else {
        bf[0] = bf[1] = bf[2] = bf[3] = 0;
    }
    if (!(o = op_add(OP_PIPE))) return 0;
    o->pipe = pipe;
    o->a = 1;
    rec_uniform(1, 1, &pc, sizeof pc);
    rec_uniform(1, 2, &pb, sizeof pb);
    {
        SDL_GPUTextureSamplerBinding b[13];
        for (n = 0; n < 4; n++) {
            b[n].texture = srv[n] ? srv[n] : s_dummy_2d;
            b[n].sampler = (SDL_GPUSampler *)smp[n];
            b[4 + n].texture = srv[4 + n] ? srv[4 + n] : s_dummy_cube;
            b[4 + n].sampler = (SDL_GPUSampler *)smp[n];
            b[9 + n].texture = srv[9 + n] ? srv[9 + n] : s_dummy_volume;
            b[9 + n].sampler = (SDL_GPUSampler *)smp[n];
        }
        b[8].texture = s_dummy_2d;  /* reserved slot */
        b[8].sampler = s_linear_clamp;
        rec_samplers(b, 13);
    }
    s_last_draw_state.vp.w = (float)(s ? s->iw : d->iw);
    s_last_draw_state.vp.h = (float)(s ? s->ih : d->ih);
    s_last_draw_state.vp.max_depth = 1;
    s_last_draw_state.sc = scissor_rect(st, gw, gh);
    s_last_draw_state.blend.r = bf[0]; s_last_draw_state.blend.g = bf[1];
    s_last_draw_state.blend.b = bf[2]; s_last_draw_state.blend.a = bf[3];
    s_last_draw_state.ref = (uint8_t)(st->stencil_ref & 0xFF);
    *out_s = s;
    *out_gw = gw;
    *out_gh = gh;
    *out_zmax = zf == 1 ? 0xFFFFu : 0xFFFFFFu;
    /* Not a draw that reads its own target or a depth buffer: the next one must see what this one drew. */
    if ((s_setup_kept = own) != 0) {
        kept.st = *st; kept.topology = topology; kept.epoch = s_epoch;
        kept.s = s; kept.gw = gw; kept.gh = gh; kept.zmax = *out_zmax;
    }
    return 1;
}

#define NV_VSH_SLOTS 136

int nv2a_d3d_widescreen(void)
{
    return widen() > 1.001f;
}

/* Last presentation rectangle, normalized to client coordinates. */
static float s_present_rect[4];
static SDL_SpinLock s_present_lock;

void nv2a_d3d_get_present_rect(float present[4])
{
    SDL_LockSpinlock(&s_present_lock);
    memcpy(present, s_present_rect, sizeof s_present_rect);
    SDL_UnlockSpinlock(&s_present_lock);
}

/* ------------------------------------------------ z-pass pixel counting */

/* NV097_SET_ZPASS_PIXEL_COUNT_ENABLE / CLEAR_REPORT_VALUE / GET_REPORT.
 * SDL3 GPU has no occlusion queries: each draw made while counting is also
 * drawn, before itself, into a float target of the same size with additive
 * blending (depth and stencil tested, nothing written to them); the count is
 * that target's sum, read back when the title asks for the report. */
static int s_zpass_on;
static uint64_t s_zpass;
static SDL_GPUTexture *s_zcount;
static uint32_t s_zcount_w, s_zcount_h;
static int s_zcount_clear, s_zcount_used;

static void zpass_collect(void);

void nv2a_d3d_zpass_enable(int on)
{
    if (!nv2a_d3d_init()) return;
    zpass_collect();
    s_zpass_on = on != 0;
}

void nv2a_d3d_zpass_clear(void)
{
    zpass_collect();
    s_zpass = 0;
}

/* A block of a render target in guest pixels (nearest sampling when the host
 * target is scaled), B8G8R8A8 with the alpha kept raw: the 2D engine's blits
 * from a surface the GPU drew into (nv2a_pb_exec.c) read it this way. */
/* A read of a surface's guest pixels: the host pixels it covers, downloaded into tb. */
typedef struct {
    SDL_GPUTransferBuffer *tb;
    uint32_t cap, x, y, w, h, sw, sh, iw, ih, hx0, hy0, bw, bh;
} SurfRead;

/* The read's download buffer, kept and grown on demand. A read is waited for before its buffer is reused. */
static int read_buffer(SurfRead *q, uint32_t bytes)
{
    SDL_GPUTransferBufferCreateInfo ci;
    if (q->tb && bytes <= q->cap) return 1;
    if (q->tb) SDL_ReleaseGPUTransferBuffer(s_dev, q->tb);
    memset(&ci, 0, sizeof ci);
    ci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    ci.size = bytes < 64u * 1024u ? 64u * 1024u : bytes;
    q->tb = SDL_CreateGPUTransferBuffer(s_dev, &ci);
    q->cap = q->tb ? ci.size : 0;
    return q->tb != NULL;
}

static int surf_read_record(SurfRead *q, uint32_t phys, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    Surface *s;
    SDL_GPUTextureRegion r;
    SDL_GPUTextureTransferInfo info;
    uint32_t hx0, hy0, hx1, hy1, bw, bh;
    if (!s_dev || !w || !h) return 0;
    s = surface_find(phys);
    if (!s || !s->tex || s->bpp != 4 || !s->w || !s->h || x + w > s->w || y + h > s->h || s->clear) return 0;
    hx0 = (uint32_t)((uint64_t)x * s->iw / s->w);
    hy0 = (uint32_t)((uint64_t)y * s->ih / s->h);
    hx1 = (uint32_t)((uint64_t)(x + w) * s->iw / s->w);
    hy1 = (uint32_t)((uint64_t)(y + h) * s->ih / s->h);
    if (hx1 <= hx0) hx1 = hx0 + 1;
    if (hy1 <= hy0) hy1 = hy0 + 1;
    if (hx1 > s->iw || hy1 > s->ih) return 0;
    bw = hx1 - hx0; bh = hy1 - hy0;
    if (!read_buffer(q, bw * bh * 4) || !copy_begin()) return 0;
    memset(&r, 0, sizeof r);
    memset(&info, 0, sizeof info);
    r.texture = s->tex; r.x = hx0; r.y = hy0; r.w = bw; r.h = bh; r.d = 1;
    info.transfer_buffer = q->tb;
    SDL_DownloadFromGPUTexture(s_copy, &r, &info);
    copy_end();
    q->x = x; q->y = y; q->w = w; q->h = h; q->sw = s->w; q->sh = s->h; q->iw = s->iw; q->ih = s->ih;
    q->hx0 = hx0; q->hy0 = hy0; q->bw = bw; q->bh = bh;
    return 1;
}

/* The downloaded pixels at guest size, once the GPU is done with them. */
static int surf_read_take(const SurfRead *q, uint8_t *out, uint32_t pitch)
{
    const uint8_t *m = (const uint8_t *)SDL_MapGPUTransferBuffer(s_dev, q->tb, false);
    uint32_t i, j;
    if (!m) return 0;
    for (j = 0; j < q->h; j++) {
        uint32_t hy = (uint32_t)(((uint64_t)(q->y + j) * 2 + 1) * q->ih / ((uint64_t)q->sh * 2));
        const uint32_t *row;
        uint32_t *o = (uint32_t *)(out + (size_t)j * pitch);
        hy = hy < q->hy0 ? 0 : hy - q->hy0;
        if (hy >= q->bh) hy = q->bh - 1;
        row = (const uint32_t *)(m + (size_t)hy * q->bw * 4);
        for (i = 0; i < q->w; i++) {
            uint32_t hx = (uint32_t)(((uint64_t)(q->x + i) * 2 + 1) * q->iw / ((uint64_t)q->sw * 2));
            hx = hx < q->hx0 ? 0 : hx - q->hx0;
            if (hx >= q->bw) hx = q->bw - 1;
            o[i] = row[hx];
        }
    }
    SDL_UnmapGPUTransferBuffer(s_dev, q->tb);
    return 1;
}

int nv2a_d3d_surface_read(uint32_t phys, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t *out)
{
    static SurfRead q;
    SDL_GPUFence *fence = NULL;
    if (!out || !surf_read_record(&q, phys, x, y, w, h)) return 0;
    submit(&fence);
    if (fence) {
        wait_for_fence(&fence);
        SDL_ReleaseGPUFence(s_dev, fence);
    }
    return surf_read_take(&q, (uint8_t *)out, w * 4);
}

/* Reads the title made with the 2D engine, finished when the GPU gets there (nv2a_d3d_surface_copy_later):
 * waiting for a few pixels at the end of a frame meant waiting for the whole frame, 10 ms of every step. */
static struct { SurfRead q; SDL_GPUFence *fence; uint8_t *dst; uint32_t pitch;
                SDL_GPUTexture *patch; uint32_t pw, ph; } s_later[4];
static unsigned s_later_head;

static int later_finish(int wait)
{
    while (s_later_n) {
        unsigned k = s_later_head;
        if (s_later[k].fence) {
            if (!wait && !SDL_QueryGPUFence(s_dev, s_later[k].fence)) return 0;
            wait_for_fence(&s_later[k].fence);
            SDL_ReleaseGPUFence(s_dev, s_later[k].fence);
            s_later[k].fence = NULL;
        }
        surf_read_take(&s_later[k].q, s_later[k].dst, s_later[k].pitch);
        s_later_head = (k + 1) % 4;
        s_later_n--;
    }
    return 1;
}

/* All of it, when any queued copy lands in [p, p + bytes). */
static void later_touch(const uint8_t *p, size_t bytes)
{
    unsigned i;
    for (i = 0; i < s_later_n; i++) {
        unsigned k = (s_later_head + i) % 4;
        if (s_later[k].dst < p + bytes && p < s_later[k].dst + (size_t)s_later[k].pitch * s_later[k].q.h) {
            later_finish(1);
            return;
        }
    }
}

/* A picture the queued copies land in is patched on the GPU (later_patch), with no wait: 1. The formats that
 * cannot be are waited for, and texture_get_impl then finds the pixels in guest memory: 0. */
static int later_before(const NvD3DTexture *t)
{
    TexLayout L;
    const uint8_t *p = guest(t->addr);
    unsigned i;
    int hit = 0;
    if (!tex_layout(t, &L) || !guest_ok(t->addr, L.total)) return 0;
    for (i = 0; i < s_later_n; i++) {
        unsigned k = (s_later_head + i) % 4;
        size_t off = (size_t)(s_later[k].dst - p);
        if (s_later[k].dst + (size_t)s_later[k].pitch * s_later[k].q.h <= p || s_later[k].dst >= p + L.total) continue;
        if (L.kind != K_LIN || (t->color != 0x12 && t->color != 0x1E) || s_later[k].dst < p || !s_later[k].patch ||
            t->pitch != s_later[k].pitch || off % t->pitch / 4 + s_later[k].q.w > t->width ||
            off / t->pitch + s_later[k].q.h > t->height) {
            later_finish(1);
            return 0;
        }
        hit = 1;
    }
    return hit;
}

static void later_patch(const NvD3DTexture *t, SDL_GPUTexture *v)
{
    const uint8_t *p = guest(t->addr);
    unsigned i;
    for (i = 0; i < s_later_n; i++) {
        unsigned k = (s_later_head + i) % 4;
        SDL_GPUTextureLocation a, b;
        size_t off = (size_t)(s_later[k].dst - p);
        if (s_later[k].dst < p || off >= (size_t)t->pitch * t->height || !copy_begin()) continue;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        a.texture = s_later[k].patch;
        b.texture = v; b.x = (uint32_t)(off % t->pitch / 4); b.y = (uint32_t)(off / t->pitch);
        SDL_CopyGPUTextureToTexture(s_copy, &a, &b, s_later[k].q.w, s_later[k].q.h, 1, false);
    }
}

/* The same guest pixels as surf_read_take gives, as a small texture. */
static void later_make_patch(unsigned k, SDL_GPUTexture *src)
{
    const SurfRead *q = &s_later[k].q;
    SDL_GPUBlitInfo bi;
    if (!s_later[k].patch || s_later[k].pw < q->w || s_later[k].ph < q->h) {
        release_texture(&s_later[k].patch);
        s_later[k].pw = q->w < 64 ? 64 : q->w; s_later[k].ph = q->h < 64 ? 64 : q->h;
        s_later[k].patch = make_texture(s_later[k].pw, s_later[k].ph, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
        if (!s_later[k].patch) return;
    }
    memset(&bi, 0, sizeof bi);
    bi.source.texture = src; bi.source.x = q->hx0; bi.source.y = q->hy0; bi.source.w = q->bw; bi.source.h = q->bh;
    bi.destination.texture = s_later[k].patch; bi.destination.w = q->w; bi.destination.h = q->h;
    bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
    bi.filter = SDL_GPU_FILTER_NEAREST;
    SDL_BlitGPUTexture(s_cmd, &bi);
}

static int surface_copy_later(uint32_t phys, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *dst, uint32_t pitch)
{
    unsigned k;
    if (!w) { later_touch(dst, pitch); return 1; }
    if (s_later_n == 4) later_finish(1);
    k = (s_later_head + s_later_n) % 4;
    if (!surf_read_record(&s_later[k].q, phys, x, y, w, h)) return 0;
    later_make_patch(k, surface_find(phys)->tex);
    submit(&s_later[k].fence);
    s_later[k].dst = dst;
    s_later[k].pitch = pitch;
    s_later_n++;
    return 1;
}

uint32_t nv2a_d3d_zpass_read(void)
{
    double px;
    zpass_collect();
    /* In guest pixels: the host target has scale^2 as many. */
    px = (double)s_zpass / ((double)s_cur_sx * s_cur_sy);
    return px > 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)px;
}

/* ------------------------------------------- vertex processing on the GPU */

static uint32_t s_zero_block[4];
static int particle_draw(const UbConsts *u);

static void (*s_draw_hook)(const NvD3DState *);
/* Called ahead of every guest draw; the hook may use nv2a_sdlgpu_host_draw_replayable. */
void nv2a_sdlgpu_set_draw_hook(void (*hook)(const NvD3DState *)) { s_draw_hook = hook; }

/* Draw bisect (diagnostic). RECOMP_DRAW_LIMIT=<file>: the file holds an integer K, read once a frame;
 * draws numbered above K within the frame are skipped, so a held scene can be re-rendered with fewer
 * draws to find which one paints a pixel. Without the file (or K < 0) nothing is skipped. With
 * RECOMP_DRAW_INFO set the K-th draw's state is logged once per frame. */
static int draw_gated(const NvD3DState *st, int program, uint32_t ni)
{
    static const char *path = (const char *)-1;
    static uint32_t frame, n;
    static long limit = -1;
    if (path == (const char *)-1) path = getenv("RECOMP_DRAW_LIMIT");
    if (!path) return 0;
    if (frame != s_frame) {
        FILE *f = fopen(path, "rb");
        frame = s_frame;
        n = 0;
        limit = -1;
        if (f) {
            if (fscanf(f, "%ld", &limit) != 1) limit = -1;
            fclose(f);
        }
    }
    if (limit >= 0 && (long)n == limit && getenv("RECOMP_DRAW_INFO")) {
        fprintf(stderr, "[DRAW %ld] frame %u prog %d idx %u stage %04X blend %u s=%X d=%X eq=%X z %u/%u func %X "
                "cmask %08X clip %ux%u tex %08X/%08X/%08X/%08X fmt %X/%X/%X/%X\n",
                limit, s_frame, program, ni, st->rc_seen ? st->rc.stage_program : 0, st->blend_enable,
                st->blend_sfactor, st->blend_dfactor, st->blend_equation, st->depth_test, st->depth_mask,
                st->depth_func, st->color_mask,
                st->clip_w, st->clip_h, st->tex[0].addr, st->tex[1].addr, st->tex[2].addr, st->tex[3].addr,
                st->tex[0].color, st->tex[1].color, st->tex[2].color, st->tex[3].color);
        if (st->rc_seen) {
            uint32_t q;
            fprintf(stderr, "[DRAW %ld] rc control %08X final %08X %08X c0 %08X c1 %08X\n", limit, st->rc.control, st->rc.final0, st->rc.final1,
                    st->rc.final_c0, st->rc.final_c1);
            for (q = 0; q < (st->rc.control & 0xFF) && q < 8; q++)
                fprintf(stderr, "[DRAW %ld]  stage %u color icw %08X ocw %08X alpha icw %08X ocw %08X f0 %08X f1 %08X\n", limit, q,
                        st->rc.color_icw[q], st->rc.color_ocw[q], st->rc.alpha_icw[q], st->rc.alpha_ocw[q], st->rc.factor0[q], st->rc.factor1[q]);
        }
        fflush(stderr);
    }
    return limit >= 0 && (long)n++ > limit;
}

void nv2a_d3d_draw_ub(const NvD3DState *st, int topology, const NvD3DAttrib attr[16],
                      const float def[16][4], int program, const uint32_t *idx, uint32_t ni,
                      uint32_t lo, uint32_t hi, const float (*pos)[4])
{
    static float *dx;
    static uint32_t dx_cap;
    static uint32_t zero_prog[NV_VSH_SLOTS][4];
    static float zero_consts[192][4];
    struct { const uint8_t *base; uint32_t stride, span; } grp[16];
    uint32_t ngrp = 0, i, count = hi - lo + 1, gw, gh, zmax, gof[16];
    UbConsts uc;
    Surface *s;
    uint8_t *p;
    uint32_t total = 0, at = 0, ib_bytes = ni * 4, need, first_index;
    float squeeze = 1.0f, shift = 0.0f, yscale = 1.0f;
    int use_dx = 0;
    int64_t t_draw;
    uint32_t vhash = 0, vcpu = 0;
    uint32_t vstart, vlen = 0, still = 0;
    /* Where each draw's vertices went. Split screen draws the same buildings for every player: 14 of the 20 MB a
     * step were vertices the same command buffer held already. Shared only by draws whose vertices were these the
     * frame before too, as those that move are blended where they lie (rec_vblend). */
    static struct { uint64_t key; uint32_t hash, flip, cmd, vstart, vcpu, still; } sent[8192], *was = NULL;

    if (!nv2a_d3d_init() || !ni || hi < lo || ib_bytes > IB_BYTES)
        return;
    if (s_draw_hook) s_draw_hook(st);
    if (draw_gated(st, program, ni))
        return;
    memset(&uc, 0, sizeof uc);
    memcpy(uc.def, def, sizeof uc.def);
    for (i = 0; i < 16; i++) {
        uint32_t g, bytes = attr_bytes(attr[i].type, attr[i].size);
        if (!attr[i].enabled) continue;
        uc.at[i][2] = attr[i].type;
        uc.at[i][3] = attr[i].size;
        if (!attr[i].data || !bytes) { uc.at[i][2] = 0xFF; continue; }
        for (g = 0; g < ngrp; g++)
            if (grp[g].stride == attr[i].stride && attr[i].data >= grp[g].base &&
                attr[i].data + bytes <= grp[g].base + (attr[i].stride ? attr[i].stride : 64))
                break;
        if (g == ngrp) {
            grp[g].base = attr[i].data;
            grp[g].stride = attr[i].stride;
            grp[g].span = 0;
            ngrp++;
        }
        if ((uint32_t)(attr[i].data - grp[g].base) + bytes > grp[g].span)
            grp[g].span = (uint32_t)(attr[i].data - grp[g].base) + bytes;
        gof[i] = g;
        uc.at[i][0] = (uint32_t)(attr[i].data - grp[g].base);
        uc.at[i][1] = attr[i].stride;
    }
    for (i = 0; i < ngrp; i++)
        total += (((grp[i].stride ? (count - 1) * grp[i].stride : 0) + grp[i].span) + 15) & ~15u;
    need = total + count * 4;
    if (need > VB_BYTES)
        return;
    /* Room for this draw's data in the current command buffer, or a new one. */
    if (need > VB_BYTES - s_vpos || ib_bytes > IB_BYTES - s_ipos)
        submit(NULL);

    t_draw = s_prof_on > 0 ? qpc() : 0;
    s_prof_draws++;
    if (!setup_pipeline(st, topology, &s, &gw, &gh, &zmax, 1))
        return;
    if (pos && s && s->sx > s->sy * 1.001f && s_overlay.place) {
        float xlo = 1e30f, xhi = -1e30f, ylo = 1e30f, yhi = -1e30f;
        uint32_t k;
        int flat = 1;
        for (k = 0; k < ni && flat; k++) {
            const float *v = pos[idx[k] - lo];
            if (v[3] != 1.0f) flat = 0;
            if (v[0] < xlo) xlo = v[0];
            if (v[0] > xhi) xhi = v[0];
            if (v[1] < ylo) ylo = v[1];
            if (v[1] > yhi) yhi = v[1];
        }
        if (flat) {
            NvOverlayDraw d;
            if (count > dx_cap) {
                float *nd = (float *)realloc(dx, (size_t)count * sizeof *nd);
                if (nd) { dx = nd; dx_cap = count; }
            }
            d.pos = pos; d.idx = idx; d.attrib = attr; d.ni = ni; d.lo = lo; d.count = count;
            d.per = topology == NV_D3D_TRIANGLES ? 3 : topology == NV_D3D_LINES ? 2 : 1;
            d.gw = (float)gw; d.gh = (float)gh; d.narrow = s->sy / s->sx;
            d.x0 = xlo; d.y0 = ylo; d.x1 = xhi; d.y1 = yhi;
            d.tex = s_draw_tex_addr; d.textured = s_draw_textured; d.reads_wide = s_draw_reads_wide;
            use_dx = s_overlay.place(&d, count <= dx_cap ? dx : NULL, &squeeze, &shift);
        }
    }

    /* setup_pipeline may have submitted (a full upload ring): recheck room. */
    if (need > VB_BYTES - s_vpos || ib_bytes > IB_BYTES - s_ipos)
        return;
    if (!(p = ring_reserve(s_vtb, &s_vmap, &s_vpos, &s_vcmd, VB_BYTES, total + (use_dx ? count * 4 : 0))))
        return;
    vstart = s_vpos;
    if (rec_on() && !use_dx && !particle_draw(&uc)) {
        uint64_t key = hash_mem((const uint8_t *)grp, ngrp * sizeof *grp) ^ ((uint64_t)lo << 32 | count) * 0x9E3779B97F4A7C15ull;
        was = &sent[(key ^ key >> 32) & 8191];
        if (was->key != key) { memset(was, 0, sizeof *was); was->key = key; }
        else if (was->still && was->flip == s_flips && was->cmd == s_cmd_serial) {
            const uint8_t *held = rec_vertices(was->vcpu);
            for (i = 0; i < ngrp; i++) {
                uint32_t bytes = (grp[i].stride ? (count - 1) * grp[i].stride : 0) + grp[i].span;
                if (memcmp(held, grp[i].base + (size_t)lo * grp[i].stride, bytes)) break;
                held += (bytes + 15) & ~15u;
            }
            if (i == ngrp) { vstart = was->vstart; vcpu = was->vcpu; vhash = was->hash; vlen = total; still = 1; }
        }
    }
    {
        uint32_t goff[16];
        /* While frames are kept the bytes are put together in the kept copy (ordinary memory) and copied to the
         * upload ring as one block: the ring is write-combined, too slow to read back. */
        uint8_t *dst = rec_on() && !vlen ? rec_reserve_vertices(total + (use_dx ? count * 4 : 0), &vcpu) : NULL;
        if (!dst) dst = p;
        for (i = 0; i < ngrp; i++) {
            uint32_t bytes = (grp[i].stride ? (count - 1) * grp[i].stride : 0) + grp[i].span;
            uint32_t room = (bytes + 15) & ~15u;
            if (!vlen) {
                memcpy(dst + at, grp[i].base + (size_t)lo * grp[i].stride, bytes);
                memset(dst + at + bytes, 0, room - bytes);      /* hashed too */
            }
            goff[i] = vstart + at;
            at += room;
        }
        for (i = 0; i < 16; i++)
            if (attr[i].enabled && uc.at[i][2] != 0xFF)
                uc.at[i][0] += goff[gof[i]];
        if (s_overlay.sanitize_vertex_upload && !vlen)
            for (i = 0; i < 16; ++i)
                if (attr[i].enabled && attr[i].data && uc.at[i][2] != 0xFF)
                    s_overlay.sanitize_vertex_upload(dst + uc.at[i][0] - s_vpos, &attr[i], i, lo, count);
        uc.info[2] = 0xFFFFFFFFu;
        if (use_dx) {
            memcpy(dst + at, dx, count * 4);
            uc.info[2] = s_vpos + at;
            at += count * 4;
        }
        if (vlen) at = 0;           /* nothing sent */
        else if (dst != p) {
            memcpy(p, dst, at);
            vlen = at;
            vhash = vertex_hash(dst, at) ^ count;
            if (was) {
                was->still = still = was->hash == vhash && (was->flip != s_flips || was->still);
                was->hash = vhash; was->flip = s_flips; was->cmd = s_cmd_serial; was->vstart = vstart; was->vcpu = vcpu;
            }
        }
    }
    if (!(p = ring_reserve(s_itb, &s_imap, &s_ipos, &s_icmd, IB_BYTES, ib_bytes)))
        return;
    copy_indices((uint32_t *)p, idx, ni, lo, topology, st->flat_shade);
    first_index = s_ipos / 4;

    uc.info[1] = program ? 1u : 0u;
    {
        uint32_t start = 0, pver = 0, cver = 0;
        const uint32_t (*prog)[4] = nv2a_vsh_program(&start, &pver);
        const float (*consts)[4] = nv2a_vsh_constants(&cver);
        if (program) {
            if (!prog || !consts) return;
            uc.info[0] = start;
        }
        /* Every slot the vertex shader declares gets data at least once per
         * command buffer; equal data is not pushed again (rec_uniform). */
        rec_vsh_uniform(2, prog ? (const void *)prog : (const void *)zero_prog, NV_VSH_SLOTS * 16, pver);
        rec_vsh_uniform(3, consts ? (const void *)consts : (const void *)zero_consts, 192 * 16, cver);
        rec_uniform(0, 1, s_zero_block, sizeof s_zero_block);
    }
    uc.map[0] = 2.0f / (float)gw;
    uc.map[1] = 2.0f / (float)gh;
    uc.map[2] = 1.0f / (float)zmax;
    uc.map[3] = squeeze;
    uc.fogi[0] = st->fog_enable;
    uc.fogi[1] = st->fog_mode;
    uc.fogf[0] = st->fog_param[0];
    uc.fogf[1] = st->fog_param[1];
    uc.place[0] = shift;
    uc.place[1] = yscale;
    vertex_alignment(&s_overlay, s ? s->w : 0, s ? s->h : 0, uc.place);
    rec_uniform(0, 0, &uc, sizeof uc);
    rec_uniform(1, 0, s_zero_block, sizeof s_zero_block);
    {
        Op *dop = draw_op(OP_DRAWI, ni, first_index);
        /* Lamp flares find out whether they are visible by sampling a mask the title builds each step with a
         * copy through guest memory. Frame interpolation moves them, the marks in the mask and where they look
         * together (lights_blend). */
        if (dop) dop->pin = (uint8_t)s_draw_pin;
        if (dop && vlen) {
            dop->c = vhash;
            dop->vstart = vstart;
            dop->vlen = vlen;
            dop->vcpu = vcpu;
            dop->still = (uint8_t)still;
        }
    }
    s_vpos += (at + 255) & ~255u;
    s_ipos += (ib_bytes + 255) & ~255u;
    s_b.v1 = s_vpos;
    s_b.i1 = s_ipos;
    if (s_zpass_on && s) {
        /* Count the draw's passing pixels: the same draw again, before the
         * real one would be wrong (it has been recorded already), so the
         * count pass tests against depth as it stands after this draw only
         * when the draw does not write depth; that is how titles issue
         * visibility tests (depth writes off). */
        extern void nv2a_sdlgpu_zcount(const NvD3DState *st, Surface *s, uint32_t first_index,
                                       uint32_t ni, const UbConsts *uc);
        nv2a_sdlgpu_zcount(st, s, first_index, ni, &uc);
    }
    s_prof_verts += count;
    if (s_prof_on > 0) s_prof[PROF_DRAW] += qpc() - t_draw;
}

/* The count pass for one draw (see z-pass above): its vertex data is already
 * in this command buffer's rings, so only the pipeline and target differ. */
void nv2a_sdlgpu_zcount(const NvD3DState *st, Surface *s, uint32_t first_index,
                        uint32_t ni, const UbConsts *uc)
{
    PipeKey k;
    SDL_GPUGraphicsPipeline *pipe;
    Op *o;
    Depth *d = s_cur_ds;
    SDL_GPUTexture *depth = s_b.depth;
    int none = 0;
    (void)uc;
    if (!s_zcount || s_zcount_w != s->iw || s_zcount_h != s->ih) {
        release_texture(&s_zcount);
        s_zcount = make_texture(s->iw, s->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, USAGE_TARGET);
        if (!s_zcount) return;
        s_zcount_w = s->iw; s_zcount_h = s->ih;
        s_zcount_clear = 1;
    }
    /* The batch's draws so far, then the count target with the same depth. */
    target(s_zcount, &s_zcount_clear, depth, NULL);
    pipe_key_plain(&k, SH_UB_VS, SH_CLEAR_PS, FMT_R32F, SDL_GPU_PRIMITIVETYPE_TRIANGLELIST);
    k.depth = depth ? 1 : 0;
    k.blend_enable = 1;
    k.sf = 0x0001; k.df = 0x0001; k.eq = 0x8006;
    if (d && depth) {
        k.zt = st->depth_test ? 1 : 0;
        k.zfunc = (uint8_t)(st->depth_func & 7);
        k.st = st->stencil_test ? 1 : 0;
        k.sfunc = (uint8_t)(st->stencil_func & 7);
        k.rmask = (uint8_t)st->stencil_func_mask;
    }
    if (!(pipe = pipeline(&k))) return;
    if (!(o = op_add(OP_PIPE))) return;
    o->pipe = pipe;
    o->a = 1;
    {
        /* clear_ps returns ccol: one per pixel that passes. */
        float one[8] = { 1, 0, 0, 0, 0, 0, 0, 0 };
        rec_uniform(1, 0, one, sizeof one);
    }
    o = draw_op(OP_DRAWI, ni, first_index);
    s_zcount_used = 1;
    (void)none;
    /* Back to the real target for the draws that follow. */
    target(s->tex, &s->clear, s_cur_ds ? s_cur_ds->tex : NULL, s_cur_ds ? &s_cur_ds->clear : NULL);
}

static void zpass_collect(void)
{
    SDL_GPUTransferBuffer *tb;
    SDL_GPUFence *fence = NULL;
    SDL_GPUTextureRegion r;
    SDL_GPUTextureTransferInfo info;
    uint32_t levels = 1, m, lw, lh;
    SDL_GPUTexture *sum;
    if (!s_zcount_used) return;
    s_zcount_used = 0;
    rec_outside_begin();         /* the sum texture does not outlive this call */
    /* Sum: mipmaps of the count target average it; the last level times the
     * pixel count is the total. */
    m = s_zcount_w > s_zcount_h ? s_zcount_w : s_zcount_h;
    while (m > 1) { m >>= 1; levels++; }
    sum = make_texture(s_zcount_w, s_zcount_h, levels, 0, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, USAGE_TARGET);
    if (!sum) { rec_outside_end(); return; }
    copy_texture(sum, 0, s_zcount, 0, s_zcount_w, s_zcount_h);
    copy_end();
    if (!cmd()) { destroy_texture(sum); rec_outside_end(); return; }
    SDL_GenerateMipmapsForGPUTexture(s_cmd, sum);
    {
        SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, 4, 0 };
        tb = SDL_CreateGPUTransferBuffer(s_dev, &ci);
    }
    if (!tb || !copy_begin()) { destroy_texture(sum); rec_outside_end(); return; }
    memset(&r, 0, sizeof r);
    memset(&info, 0, sizeof info);
    r.texture = sum; r.mip_level = levels - 1; r.w = r.h = r.d = 1;
    info.transfer_buffer = tb;
    SDL_DownloadFromGPUTexture(s_copy, &r, &info);
    copy_end();
    submit(&fence);
    if (fence) {
        float avg = 0;
        const float *v;
        wait_for_fence(&fence);
        SDL_ReleaseGPUFence(s_dev, fence);
        v = (const float *)SDL_MapGPUTransferBuffer(s_dev, tb, false);
        if (v) { avg = *v; SDL_UnmapGPUTransferBuffer(s_dev, tb); }
        lw = s_zcount_w; lh = s_zcount_h;
        s_zpass += (uint64_t)(avg * (double)lw * (double)lh + 0.5);
    }
    SDL_ReleaseGPUTransferBuffer(s_dev, tb);
    destroy_texture(sum);
    rec_outside_end();
    s_zcount_clear = 1;          /* counts start again from zero */
}

/* ------------------------------------------------------------------ clear */

void nv2a_d3d_clear(const NvD3DState *st, uint32_t flags, uint32_t color,
                    uint32_t zstencil, uint32_t x0, uint32_t y0,
                    uint32_t x1, uint32_t y1)
{
    Surface *s;
    Depth *d;
    uint32_t gw, gh, zf, mask = 0;
    float cc[8];
    PipeKey k;
    SDL_GPUGraphicsPipeline *pipe;
    Op *o;
    int zclear = (flags & 1) != 0, sclear = (flags & 2) != 0;

    if (!nv2a_d3d_init())
        return;
    if (!bind_targets(st, zclear || sclear, &s, &d, &gw, &gh))
        return;
    if (s) {
        if (flags & 0x10) mask |= SDL_GPU_COLORCOMPONENT_R;
        if (flags & 0x20) mask |= SDL_GPU_COLORCOMPONENT_G;
        if (flags & 0x40) mask |= SDL_GPU_COLORCOMPONENT_B;
        if ((flags & 0x80) && surface_alpha_mode(s->color_fmt) < 0)
            mask |= SDL_GPU_COLORCOMPONENT_A;
    }
    if (!d) { zclear = sclear = 0; }
    if (!mask && !zclear && !sclear)
        return;
    if (s && mask) s->gpu_dirty = 1;
    zf = (st->surface_format >> 4) & 0xF;
    unpack4(color, cc);
    if (s && (s->color_fmt & 0xF) == 0x3) {
        cc[0] = (float)(((color >> 19) & 31) * 255 / 31) / 255.0f;
        cc[1] = (float)(((color >> 10) & 63) * 255 / 63) / 255.0f;
        cc[2] = (float)(((color >> 3) & 31) * 255 / 31) / 255.0f;
    }
    memset(cc + 4, 0, 16);
    cc[4] = zf == 1 ? (float)(zstencil & 0xFFFF) / 65535.0f
                    : (float)(zstencil >> 8) / 16777215.0f;
    if (x1 >= gw) x1 = gw - 1;
    if (y1 >= gh) y1 = gh - 1;
    if (x0 > x1 || y0 > y1)
        return;
    if (d && zclear) d->depth_mode = st->z_perspective ? 2 : 1;
    pipe_key_plain(&k, SH_CLEAR_VS, SH_CLEAR_PS, s ? FMT_BGRA8 : FMT_NONE,
                   SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP);
    k.write_mask = (uint8_t)mask;
    k.depth = d ? 1 : 0;
    k.zt = (uint8_t)zclear; k.zw = (uint8_t)zclear; k.zfunc = 7;
    k.st = (uint8_t)sclear; k.sfunc = 7; k.rmask = 0xFF; k.wmask = 0xFF;
    k.sfail = k.szfail = k.szpass = sop_code(0x1E01);
    if (!(pipe = pipeline(&k))) return;
    if (!(o = op_add(OP_PIPE))) return;
    o->pipe = pipe;
    rec_uniform(0, 0, cc, sizeof cc);
    rec_uniform(1, 0, cc, sizeof cc);
    s_last_draw_state.vp.x = s_last_draw_state.vp.y = 0;
    s_last_draw_state.vp.w = (float)(s ? s->iw : d->iw);
    s_last_draw_state.vp.h = (float)(s ? s->ih : d->ih);
    s_last_draw_state.vp.min_depth = 0;
    s_last_draw_state.vp.max_depth = 1;
    s_last_draw_state.sc.x = (int)(x0 * s_aa_x * s_cur_sx + 0.5f);
    s_last_draw_state.sc.y = (int)(y0 * s_aa_y * s_cur_sy + 0.5f);
    s_last_draw_state.sc.w = (int)((x1 + 1) * s_aa_x * s_cur_sx + 0.5f) - s_last_draw_state.sc.x;
    s_last_draw_state.sc.h = (int)((y1 + 1) * s_aa_y * s_cur_sy + 0.5f) - s_last_draw_state.sc.y;
    memset(&s_last_draw_state.blend, 0, sizeof s_last_draw_state.blend);
    s_last_draw_state.ref = (uint8_t)(zf == 1 ? 0 : (zstencil & 0xFF));
    draw_op(OP_DRAW, 4, 0);
}

/* ---------------------------------------------------- native host drawing */

static NvHostTarget s_host_target;

int nv2a_d3d_host_draw(const NvD3DState *st,
                       int (*draw)(const NvHostTarget *, void *), void *user)
{
    Surface *s = NULL; Depth *d = NULL; uint32_t gw, gh;
    if (!st || !draw || !nv2a_d3d_init() || !bind_targets(st,1,&s,&d,&gw,&gh) ||
        !s || !d || !d->tex || s->iw != d->iw || s->ih != d->ih) return 0;
    /* Flush also applies any pending initial target clears. */
    flush_batch();
    copy_end();
    if (!cmd()) return 0;
    NvHostTarget target = {s_dev,s_cmd,s->tex,d->tex,s->iw,s->ih,
                           d->zf == 1 ? 16u : 24u,1};
    int result = draw(&target,user);
    s_host_target = target;
    memset(s_last_uni_len,0,sizeof s_last_uni_len);
    s_cur_rt = NULL; s_cur_ds = NULL;
    if (result) { s->gpu_dirty = 1; ++s->gen; }
    return result;
}

static void rec_host(int (*draw)(const NvHostTarget *, void *), const void *user, size_t bytes);

/* nv2a_d3d_host_draw for a draw that depends only on its target and on `bytes` of plain data at `user`
 * (no pointers): frame interpolation keeps a copy and calls `draw` again for the frames it makes. */
int nv2a_sdlgpu_host_draw_replayable(const NvD3DState *st, int (*draw)(const NvHostTarget *, void *),
                                     const void *user, size_t bytes)
{
    int result = nv2a_d3d_host_draw(st, draw, (void *)user);
    if (result && rec_on()) rec_host(draw, user, bytes);
    return result;
}

/* -------------------------------------------------------------- write-back */

/* What the GPU rendered goes back to guest memory when the title flips (see
 * nv2a_d3d11.c): downloads are recorded at the flip and fenced; the ack
 * thread's polls (nv2a_d3d_writeback_busy) copy them out once done. */
typedef struct {
    uint32_t w, h;
    int pending;
    SDL_GPUTransferBuffer *tb;
    SDL_GPUTexture *down;
    int down_clear;
} WbSlot;
static WbSlot s_wb[MAX_SURFACES];
static int s_wb_pending;
static uint32_t s_wb_mask;
static SDL_GPUFence *s_wb_fence;

static void writeback_drop_surface(Surface *s)
{
    unsigned slot = (unsigned)(s - s_surf);
    s_wb[slot].pending = 0;
    s_wb_mask &= ~(1u << slot);
    s_wb_pending = s_wb_mask != 0;
}

static int wb_slot_ready(WbSlot *k, uint32_t w, uint32_t h, int need_down)
{
    if (k->tb && (k->w != w || k->h != h)) {
        SDL_ReleaseGPUTransferBuffer(s_dev, k->tb);
        release_texture(&k->down);
        memset(k, 0, sizeof *k);
    }
    if (!k->tb) {
        SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4, 0 };
        if (!(k->tb = SDL_CreateGPUTransferBuffer(s_dev, &ci))) return 0;
        k->w = w; k->h = h;
    }
    if (need_down && !k->down) {
        k->down = make_texture(w, h, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
        if (!k->down) return 0;
        k->down_clear = 1;
    }
    return 1;
}

static int wb_surface_ok(const Surface *s)
{
    return s->tex && !s->swizzled && (s->bpp == 2 || s->bpp == 4) &&
           surface_find(s->phys) == s && s->shadow && guest_ok(s->va, (size_t)s->pitch * s->h);
}

/* Read back what is ready; wait: block until all of it is. 1 when none left. */
static int writeback_finish(int wait)
{
    int i;
    if (!s_wb_pending) {
        /* Every copy was dropped while its fence was pending: release it. */
        if (s_wb_fence) {
            SDL_ReleaseGPUFence(s_dev, s_wb_fence);
            s_wb_fence = NULL;
        }
        return 1;
    }
    if (s_wb_fence) {
        if (!wait && !SDL_QueryGPUFence(s_dev, s_wb_fence))
            return 0;
        wait_for_fence(&s_wb_fence);
        SDL_ReleaseGPUFence(s_dev, s_wb_fence);
        s_wb_fence = NULL;
    }
    for (i = 0; i < MAX_SURFACES; i++) {
        Surface *s = &s_surf[i];
        WbSlot *k = &s_wb[i];
        const uint8_t *m;
        uint8_t *dst;
        uint32_t x, y, rowb;
        int amode, r565;
        if (!(s_wb_mask & (1u << i)))
            continue;
        if (!wb_surface_ok(s) || k->w != s->w || k->h != s->h) {
            k->pending = 0;
            s_wb_mask &= ~(1u << i);
            continue;
        }
        /* A busy map keeps this copy pending for the next poll. */
        if (!(m = (const uint8_t *)SDL_MapGPUTransferBuffer(s_dev, k->tb, false)))
            continue;
        k->pending = 0;
        s_wb_mask &= ~(1u << i);
        dst = (uint8_t *)guest(s->va);
        rowb = s->w * s->bpp;
        amode = surface_alpha_mode(s->color_fmt);
        r565 = (s->color_fmt & 0xF) == 0x3;
        for (y = 0; y < s->h; y++) {
            const uint32_t *src = (const uint32_t *)(m + (size_t)y * s->w * 4);
            uint8_t *row = dst + (size_t)y * s->pitch;
            /* Rows the CPU changed since the executor last looked win. */
            if (memcmp(row, s->shadow + (size_t)y * rowb, rowb))
                continue;
            if (s->bpp == 4) {
                if (amode < 0) {
                    memcpy(row, src, rowb);
                } else {
                    uint32_t a = amode ? 0xFF000000u : 0, *o = (uint32_t *)row;
                    for (x = 0; x < s->w; x++) o[x] = (src[x] & 0xFFFFFFu) | a;
                }
            } else {
                uint16_t *o = (uint16_t *)row;
                for (x = 0; x < s->w; x++) {
                    uint32_t c = src[x];
                    o[x] = r565 ? (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F))
                                : (uint16_t)((amode == 0 ? 0 : 0x8000) | ((c >> 9) & 0x7C00) |
                                             ((c >> 6) & 0x03E0) | ((c >> 3) & 0x1F));
                }
            }
            memcpy(s->shadow + (size_t)y * rowb, row, rowb);
        }
        SDL_UnmapGPUTransferBuffer(s_dev, k->tb);
    }
    s_wb_pending = s_wb_mask != 0;
    return !s_wb_pending;
}

int nv2a_d3d_writeback_busy(void)
{
    if (!later_finish(0))
        return 1;
    if (!s_wb_pending || writeback_finish(0))
        return 0;
    return 1;
}

static void writeback_surfaces(void)
{
    static int enabled = -1;
    int i;
    if (enabled < 0)
        enabled = !getenv("RECOMP_D3D_NO_WRITEBACK");
    if (!enabled)
        return;
    writeback_finish(1);
    for (i = 0; i < MAX_SURFACES; i++) {
        Surface *s = &s_surf[i];
        WbSlot *k = &s_wb[i];
        SDL_GPUTextureRegion r;
        SDL_GPUTextureTransferInfo info;
        int scaled;
        if (!s->gpu_dirty || !wb_surface_ok(s))
            continue;
        scaled = s->iw != s->w || s->ih != s->h;
        if (!wb_slot_ready(k, s->w, s->h, scaled))
            continue;
        if (scaled) {
            float x0, x1;
            guest_span(s, &x0, &x1);
            /* A failed downsample leaves the surface dirty for the next batch. */
            if (!blit_span(s->tex, NULL, k->down, &k->down_clear, s->w, s->h, -1.0f, 0, 1, x0, x1))
                continue;
        }
        if (!copy_begin()) continue;
        memset(&r, 0, sizeof r);
        memset(&info, 0, sizeof info);
        r.texture = scaled ? k->down : s->tex;
        r.w = s->w; r.h = s->h; r.d = 1;
        info.transfer_buffer = k->tb;
        SDL_DownloadFromGPUTexture(s_copy, &r, &info);
        s->gpu_dirty = 0;
        k->pending = 1;
        s_wb_mask |= 1u << i;
        s_wb_pending = 1;
    }
    copy_end();
    if (s_wb_pending)
        submit(&s_wb_fence);
}

/* ---------------------------------------------------------------- present */

static SDL_GPUTexture *s_ovl_tex;
static uint32_t s_ovl_w, s_ovl_h;
static uint32_t s_ovl_serial = 0xFFFFFFFFu;
static uint64_t s_last_present, s_last_flip;
static int64_t s_last_present_qpc;     /* when the last image the window got was due (interp_interval), or came */
static int64_t interp_interval(void);
static Surface *s_shown;

/* Read a texture back and write it as a 24-bit BMP. */
static void write_bmp(SDL_GPUTexture *tex, uint32_t w, uint32_t h, const char *path)
{
    SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4, 0 };
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(s_dev, &ci);
    SDL_GPUTextureRegion r;
    SDL_GPUTextureTransferInfo info;
    SDL_GPUFence *fence = NULL;
    const uint8_t *m;
    FILE *f;
    if (!tb || !copy_begin()) { if (tb) SDL_ReleaseGPUTransferBuffer(s_dev, tb); return; }
    memset(&r, 0, sizeof r);
    memset(&info, 0, sizeof info);
    r.texture = tex; r.w = w; r.h = h; r.d = 1;
    info.transfer_buffer = tb;
    SDL_DownloadFromGPUTexture(s_copy, &r, &info);
    copy_end();
    submit(&fence);
    if (fence) {
        wait_for_fence(&fence);
        SDL_ReleaseGPUFence(s_dev, fence);
    }
    if ((m = (const uint8_t *)SDL_MapGPUTransferBuffer(s_dev, tb, false)) != NULL) {
        uint32_t row = (w * 3 + 3) & ~3u, img = row * h, tot = 54 + img, y, x;
        uint8_t hdr[54], *line = (uint8_t *)calloc(1, row);
        f = fopen(path, "wb");
        if (f && line) {
            memset(hdr, 0, sizeof hdr);
            hdr[0] = 'B'; hdr[1] = 'M';
            memcpy(hdr + 2, &tot, 4);
            hdr[10] = 54; hdr[14] = 40;
            memcpy(hdr + 18, &w, 4);
            memcpy(hdr + 22, &h, 4);
            hdr[26] = 1; hdr[28] = 24;
            memcpy(hdr + 34, &img, 4);
            fwrite(hdr, 1, 54, f);
            for (y = 0; y < h; y++) {
                const uint8_t *src = m + (size_t)(h - 1 - y) * w * 4;
                for (x = 0; x < w; x++) {
                    line[x * 3] = src[x * 4];
                    line[x * 3 + 1] = src[x * 4 + 1];
                    line[x * 3 + 2] = src[x * 4 + 2];
                }
                fwrite(line, 1, row, f);
            }
            fprintf(stderr, "[SDLGPU] captured %s\n", path);
        }
        if (f) fclose(f);
        free(line);
        SDL_UnmapGPUTransferBuffer(s_dev, tb);
    }
    SDL_ReleaseGPUTransferBuffer(s_dev, tb);
}

/* RECOMP_PRESENT_CAPTURE=<prefix>: create <prefix>.flag to capture the next
 * presented images (as many as the flag file's number, default 1). */
static void capture_image(SDL_GPUTexture *tex, uint32_t w, uint32_t h)
{
    static const char *prefix = (const char *)-1;
    static unsigned remaining, frame;
    char path[1024];
    FILE *f;
    if (prefix == (const char *)-1) prefix = getenv("RECOMP_PRESENT_CAPTURE");
    if (!prefix) return;
    if (!remaining) {
        int count = 0;
        snprintf(path, sizeof path, "%s.flag", prefix);
        f = fopen(path, "rb");
        if (!f) return;
        if (fscanf(f, "%d", &count) != 1 || count < 1) count = 1;
        fclose(f);
        remove(path);
        remaining = (unsigned)count;
    }
    snprintf(path, sizeof path, "%s-%03u.bmp", prefix, frame++);
    write_bmp(tex, w, h, path);
    remaining--;
}

static SDL_GPUGraphicsPipeline *s_present_pipe;

/* Draw surface s (with the overlay in *pc) into a w x h target, letterboxed
 * to the display aspect when asked. */
static void composite(SDL_GPUTexture *dst, uint32_t w, uint32_t h, Surface *s,
                      PresentConsts *pc, int letterbox)
{
    float target_w = (float)w, target_h = (float)h, x0 = 0, y0 = 0;
    PipeKey k;
    SDL_GPUGraphicsPipeline *p;
    SDL_GPUTextureSamplerBinding b[4];
    int clear = 1;
    Op *o;
    if (letterbox) {
        target_h = target_w / nv2a_d3d_display_aspect();
        if (target_h > (float)h) {
            target_h = (float)h;
            target_w = target_h * nv2a_d3d_display_aspect();
        }
        x0 = ((float)w - target_w) * 0.5f;
        y0 = ((float)h - target_h) * 0.5f;
        SDL_LockSpinlock(&s_present_lock);
        s_present_rect[0] = x0 / w; s_present_rect[1] = y0 / h;
        s_present_rect[2] = target_w / w; s_present_rect[3] = target_h / h;
        SDL_UnlockSpinlock(&s_present_lock);
    }
    pc->dst_rect[0] = x0 / w * 2 - 1;
    pc->dst_rect[1] = 1 - y0 / h * 2;
    pc->dst_rect[2] = (x0 + target_w) / w * 2 - 1;
    pc->dst_rect[3] = 1 - (y0 + target_h) / h * 2;
    pc->src_uv[0] = pc->src_uv[1] = 0;
    pc->src_uv[2] = 1; pc->src_uv[3] = 1;
    pc->src_size[0] = (float)s->w; pc->src_size[1] = (float)s->h;
    pc->src_size[2] = (float)s->iw; pc->src_size[3] = (float)s->ih;
    pc->force_alpha[0] = 1.0f;
    nv2a_present_picture(pc);
    if (pc->ovl_flags[0] && s->sx > s->sy * 1.001f) {
        pc->ovl_in[2] = s->sx / s->sy;
        pc->ovl_in[3] = (float)s->w * 0.5f;
    }
    pipe_key_plain(&k, SH_PRESENT_VS, SH_PRESENT_PS, FMT_BGRA8, SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP);
    /* Outside the pipeline cache, which only the drawing thread may use. */
    if (!s_present_pipe && !(s_present_pipe = pipe_build(&k, s_shader[k.ps]))) { fail("present pipeline"); return; }
    p = s_present_pipe;
    target(dst, &clear, NULL, NULL);
    s_b.clear_color.a = 1.0f;          /* black */
    if (!(o = op_add(OP_PIPE))) return;
    o->pipe = p;
    rec_uniform(0, 0, pc, sizeof *pc);
    rec_uniform(1, 0, pc, sizeof *pc);
    b[0].texture = s->tex; b[0].sampler = s_linear_clamp;
    b[1].texture = pc->ovl_flags[0] && s_ovl_tex ? s_ovl_tex : s_dummy_2d; b[1].sampler = s_point_clamp;
    b[2].texture = s->tex; b[2].sampler = s_point_clamp;
    b[3].texture = b[1].texture; b[3].sampler = s_linear_clamp;
    rec_samplers(b, 4);
    memset(&s_last_draw_state, 0, sizeof s_last_draw_state);
    s_last_draw_state.vp.w = (float)w; s_last_draw_state.vp.h = (float)h;
    s_last_draw_state.vp.max_depth = 1;
    s_last_draw_state.sc.w = (int)w; s_last_draw_state.sc.h = (int)h;
    draw_op(OP_DRAW, 4, 0);
    s_cur_rt = NULL;
    s_cur_ds = NULL;
}

/* The overlay, uploaded when a new frame arrived, as present constants. */
static void prepare_overlay(PresentConsts *pc)
{
    XboxOverlay ovl;
    if (!xbox_FramebufferOverlay(&ovl))
        return;
    if (ovl.serial != s_ovl_serial || !s_ovl_tex) {
        uint32_t *px = scratch_pixels((size_t)ovl.in_w * ovl.in_h), x, y;
        if (px) {
            for (y = 0; y < ovl.in_h; y++)
                for (x = 0; x + 1 < ovl.in_w; x += 2)
                    yuv_pair(ovl.yuy2 + (size_t)y * ovl.pitch + x * 2, 0,
                             px + (size_t)y * ovl.in_w + x);
            if (!s_ovl_tex || s_ovl_w != ovl.in_w || s_ovl_h != ovl.in_h) {
                release_texture(&s_ovl_tex);
                s_ovl_tex = make_texture(ovl.in_w, ovl.in_h, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER);
                s_ovl_w = ovl.in_w; s_ovl_h = ovl.in_h;
            }
            if (s_ovl_tex)
                upload_texture(s_ovl_tex, 0, 0, ovl.in_w, ovl.in_h, px, ovl.in_w * ovl.in_h * 4);
        }
        s_ovl_serial = ovl.serial;
    }
    if (!s_ovl_tex)
        return;
    pc->ovl_flags[0] = 1;
    pc->ovl_flags[1] = ovl.color_key_enabled;
    pc->ovl_flags[2] = ovl.color_key;
    pc->ovl_out[0] = (float)ovl.out_x; pc->ovl_out[1] = (float)ovl.out_y;
    pc->ovl_out[2] = (float)ovl.out_w; pc->ovl_out[3] = (float)ovl.out_h;
    pc->ovl_walk[0] = ovl.start_s / 1048576.0f;
    pc->ovl_walk[1] = ovl.start_t / 1048576.0f;
    pc->ovl_walk[2] = ovl.ds_dx / 1048576.0f;
    pc->ovl_walk[3] = ovl.dt_dy / 1048576.0f;
    pc->ovl_in[0] = (float)ovl.in_w; pc->ovl_in[1] = (float)ovl.in_h;
    pc->ovl_in[2] = 1.0f;
}

/* RECOMP_CAPTURE_SURFACE: the composited guest image at internal resolution. */
static SDL_GPUTexture *s_cap_tex;
static uint32_t s_cap_w, s_cap_h;
/* The last image composited for the window, for nv2a_d3d_repeat_frame and
 * resizes: what each present blits to the swapchain. */
static SDL_GPUTexture *s_kept;
static uint32_t s_kept_w, s_kept_h;

typedef struct FlipPacing { int done; int64_t ticks; } FlipPacing;
static void pace_vblank(void);

static int pace_after_present(void)
{
    static int after = -1;
    if (after < 0) {
        const char *e = getenv("RECOMP_PACE_AFTER_PRESENT");
        after = e && atoi(e) != 0;
    }
    return after;
}

static void pace_flip(FlipPacing *pacing)
{
    int64_t begin;
    if (!pacing || pacing->done) return;
    pacing->done = 1;
    begin = qpc();
    pace_vblank();
    pacing->ticks = qpc() - begin;
    if (s_prof_on > 0) s_prof[PROF_PACE] += pacing->ticks;
}

/* RECOMP_RECORD=<file> (diagnostic): every image the window is given, as it is given, appended to <file> as
 * an int64 present time (microseconds), uint32 width and height, then BGRA rows, for as long as <file>.on
 * exists. Read-backs go through a ring of transfer buffers, so recording does not wait for the GPU. */
#define RECV_SLOTS 6
static SDL_GPUTransferBuffer *s_recv_tb[RECV_SLOTS];
static SDL_GPUFence *s_rec_fence[RECV_SLOTS];
static int64_t s_recv_t[RECV_SLOTS];
static uint32_t s_recv_w[RECV_SLOTS], s_recv_h[RECV_SLOTS];
static int s_recv_k;
/* RECOMP_INTERP_TRACE=3: what made each recorded image ([REC] time us, kind, t, moment ms). Kind 1: a frame
 * in between, 0: anything else. */
static int s_rec_kind;
static float s_rec_t;
static int64_t s_rec_moment;

/* Frames go to disk on a thread of their own, so the renderer never waits for the disk. */
typedef struct RecvBuf { struct RecvBuf *next; size_t n; uint8_t data[]; } RecvBuf;
static RecvBuf *s_wq_head, *s_wq_tail;
static int s_wq_n;
static SDL_Mutex *s_wq_lock;
static SDL_Condition *s_wq_cv;
static FILE *s_wq_out;

static int SDLCALL rec_writer(void *unused)
{
    (void)unused;
    for (;;) {
        RecvBuf *b;
        SDL_LockMutex(s_wq_lock);
        while (!s_wq_head) SDL_WaitCondition(s_wq_cv, s_wq_lock);
        b = s_wq_head;
        if (!(s_wq_head = b->next)) s_wq_tail = NULL;
        SDL_UnlockMutex(s_wq_lock);
        fwrite(b->data, 1, b->n, s_wq_out);
        fflush(s_wq_out);
        free(b);
        SDL_LockMutex(s_wq_lock);
        s_wq_n--;
        SDL_UnlockMutex(s_wq_lock);
    }
    return 0;
}

static int record_frame(void)
{
    static const char *path = (const char *)-1;
    static FILE *out;
    static char on[1024];
    static uint32_t cap;
    int k = s_recv_k;
    FILE *f;
    if (path == (const char *)-1) {
        path = getenv("RECOMP_RECORD");
        if (path) snprintf(on, sizeof on, "%s.on", path);
    }
    if (!path) return 0;
    /* This slot's last frame: done several presents ago, handed to the writer thread now. */
    if (s_rec_fence[k]) {
        const uint8_t *m;
        wait_for_fence(&s_rec_fence[k]);
        SDL_ReleaseGPUFence(s_dev, s_rec_fence[k]);
        s_rec_fence[k] = NULL;
        if (!out && (out = fopen(path, "wb")) != NULL) {
            s_wq_lock = SDL_CreateMutex();
            s_wq_cv = SDL_CreateCondition();
            s_wq_out = out;
            SDL_DetachThread(SDL_CreateThread(rec_writer, "record", NULL));
        }
        if (out && (m = (const uint8_t *)SDL_MapGPUTransferBuffer(s_dev, s_recv_tb[k], false)) != NULL) {
            size_t px = (size_t)s_recv_w[k] * s_recv_h[k] * 4;
            RecvBuf *b = s_wq_n < 96 ? (RecvBuf *)malloc(sizeof *b + 16 + px) : NULL;   /* else dropped */
            if (b) {
                uint32_t hdr[2] = { s_recv_w[k], s_recv_h[k] };
                b->next = NULL;
                b->n = 16 + px;
                memcpy(b->data, &s_recv_t[k], 8);
                memcpy(b->data + 8, hdr, 8);
                memcpy(b->data + 16, m, px);
                SDL_LockMutex(s_wq_lock);
                if (s_wq_tail) s_wq_tail->next = b; else s_wq_head = b;
                s_wq_tail = b;
                s_wq_n++;
                SDL_SignalCondition(s_wq_cv);
                SDL_UnlockMutex(s_wq_lock);
            }
            SDL_UnmapGPUTransferBuffer(s_dev, s_recv_tb[k]);
        }
    }
    if (!(f = fopen(on, "rb"))) return 0;
    fclose(f);
    if (s_kept_w * s_kept_h * 4 > cap) {
        int i;
        for (i = 0; i < RECV_SLOTS; i++) {
            if (s_rec_fence[i]) { wait_for_fence(&s_rec_fence[i]); SDL_ReleaseGPUFence(s_dev, s_rec_fence[i]); s_rec_fence[i] = NULL; }
            if (s_recv_tb[i]) SDL_ReleaseGPUTransferBuffer(s_dev, s_recv_tb[i]);
            s_recv_tb[i] = NULL;
        }
        cap = s_kept_w * s_kept_h * 4;
    }
    if (!s_recv_tb[k]) {
        SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, cap, 0 };
        if (!(s_recv_tb[k] = SDL_CreateGPUTransferBuffer(s_dev, &ci))) return 0;
    }
    {
        SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(s_cmd);
        SDL_GPUTextureRegion r;
        SDL_GPUTextureTransferInfo info;
        memset(&r, 0, sizeof r);
        memset(&info, 0, sizeof info);
        r.texture = s_kept; r.w = s_kept_w; r.h = s_kept_h; r.d = 1;
        info.transfer_buffer = s_recv_tb[k];
        SDL_DownloadFromGPUTexture(cp, &r, &info);
        SDL_EndGPUCopyPass(cp);
    }
    s_recv_t[k] = (int64_t)((double)qpc() * 1e6 / (double)qpf());
    {
        static int tr = -1;
        if (tr < 0) tr = getenv("RECOMP_INTERP_TRACE") && atoi(getenv("RECOMP_INTERP_TRACE")) >= 3;
        if (tr) fprintf(stderr, "[REC] %lld %d %.4f %.3f\n", (long long)s_recv_t[k], s_rec_kind, s_rec_t,
                        s_rec_moment * 1000.0 / (double)qpf());
        s_rec_kind = 0;
    }
    s_recv_w[k] = s_kept_w;
    s_recv_h[k] = s_kept_h;
    return 1;
}

/* The kept image to the window, with the host UI over it; 1 if presented. */
static int present_kept_image(FlipPacing *pacing)
{
    SDL_GPUTexture *sc = NULL;
    Uint32 sw = 0, sh = 0;
    int shown = 0;
    if (!s_window || !s_kept) return 0;
    copy_end();
    flush_batch();
    if (!cmd()) return 0;
    int64_t acquire_start = s_stall_log ? qpc() : 0;
    RECOMP_PROFILE_BEGIN("SDL GPU acquire swapchain");
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(s_cmd, s_window, &sc, &sw, &sh))
        fail("SDL_WaitAndAcquireGPUSwapchainTexture");
    RECOMP_PROFILE_END();
    if (s_stall_log) s_acquire_ticks += qpc() - acquire_start;
    if (sc) {
        SDL_GPUBlitInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.source.texture = s_kept;
        bi.source.w = s_kept_w; bi.source.h = s_kept_h;
        bi.destination.texture = sc;
        bi.destination.w = sw; bi.destination.h = sh;
        bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
        bi.filter = SDL_GPU_FILTER_LINEAR;
        SDL_BlitGPUTexture(s_cmd, &bi);
        xbox_FramebufferRenderHostOverlay(s_dev, s_cmd, sc);
        shown = 1;
    }
    frame_csv_init();
    if (pacing && !pace_after_present()) pace_flip(pacing);
    if ((shown || xbox_FramebufferStartHidden()) && record_frame()) {   /* a hidden test run records too */
        submit(&s_rec_fence[s_recv_k]);
        s_recv_k = (s_recv_k + 1) % RECV_SLOTS;
    } else {
        submit(NULL);
    }
    if (shown && pacing && s_frame_csv_file) frame_csv_present(qpc());
    s_last_present = SDL_GetTicks();
    if (shown) {
        /* Up to half a frame late counts as on time, or each image's own cost was added to every wait: 54 a
         * second at a limit of 60. */
        int64_t at = qpc(), step = interp_interval(), late = at - s_last_present_qpc - step;
        s_last_present_qpc = late >= 0 && late < step / 2 ? at - late : at;
    }
    return shown;
}

/* Set while a flip keeps a frame that frame interpolation will not show as it is: not a presented image. */
static int s_keep_unshown;

static int keep_surface(Surface *s)
{
    PresentConsts pc;
    uint32_t w, h;
    if (!s)
        return 0;
    memset(&pc, 0, sizeof pc);
    if (!s_show_thread) prepare_overlay(&pc);
    if (getenv("RECOMP_CAPTURE_SURFACE") && !(s_show_thread && (!s_cap_tex || s_cap_w != s->iw || s_cap_h != s->ih))) {
        if (!s_cap_tex || s_cap_w != s->iw || s_cap_h != s->ih) {
            release_texture(&s_cap_tex);
            s_cap_tex = make_texture(s->iw, s->ih, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
            s_cap_w = s->iw; s_cap_h = s->ih;
        }
        if (s_cap_tex) {
            PresentConsts cap = pc;
            composite(s_cap_tex, s->iw, s->ih, s, &cap, 0);
            capture_image(s_cap_tex, s->iw, s->ih);
        }
    }
    if (!s_window || !client_size(&w, &h)) {
        return 0;
    }
    if (!s_kept || s_kept_w != w || s_kept_h != h) {
        if (s_show_thread) return 0;    /* only the drawing thread makes textures: the next flip does */
        release_texture(&s_kept);
        s_kept = make_texture(w, h, 1, 0, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, USAGE_TARGET);
        s_kept_w = w; s_kept_h = h;
        if (!s_kept) return 0;
    }
    composite(s_kept, w, h, s, &pc, 1);
    if (!getenv("RECOMP_CAPTURE_SURFACE") && !s_keep_unshown)
        capture_image(s_kept, w, h);
    return 1;
}

static void present_surface(Surface *s, FlipPacing *pacing)
{
    s_last_present = SDL_GetTicks();
    if (!keep_surface(s)) {
        if (s && pacing) pace_flip(pacing);
        return;
    }
    if (present_kept_image(pacing))
        s->cpu_present_pending = 0;
}

/* The flip completes at the display's next vertical blank (see pace_vblank
 * in nv2a_d3d11.c): RECOMP_FPS_LIMIT=N sets the rate (default 60, 0 =
 * unpaced). The wait is SDL_DelayPrecise, then a short spin. */
static void pace_vblank(void)
{
    static int limit = -1;
    static int64_t next;
    int64_t now, freq = qpf();
    extern int xbox_FramebufferPaused(void);
    while (xbox_FramebufferPaused()) {
        SDL_Delay(50);
        fbw_sdl_pump();
        next = 0;
    }
    if (limit < 0) {
        limit = recomp_frame_limit_from_env();
    }
    if (limit <= 0)
        return;
    now = qpc();
    if (!nv_pacing_deadline(&next, now, freq, limit))
        return;
    {
        int64_t spin = freq / 1000, remain = next - now;
        if (remain > spin)
            SDL_DelayPrecise((Uint64)((double)(remain - spin) * 1e9 / (double)freq));
        while (qpc() < next) SDL_CPUPauseInstruction();
    }
}

/* Internal resolution and aspect follow the window (see display_config in
 * nv2a_d3d11.c). */
#define RESIZE_SETTLE_MS 300
static void display_config(int now)
{
    static uint32_t seen_w, seen_h, done_w, done_h;
    static uint64_t seen_at;
    const char *e = getenv("RECOMP_RENDER_SCALE");
    float scale, aspect = env_aspect();
    uint32_t w, h;
    int i, deferred;
    if (!client_size(&w, &h)) {
        if (!now) return;
        w = (uint32_t)(GUEST_H * nv2a_d3d_display_aspect()); h = GUEST_H;
    }
    if (!now) {
        if (w != seen_w || h != seen_h) { seen_w = w; seen_h = h; seen_at = SDL_GetTicks(); return; }
        if ((w == done_w && h == done_h) || SDL_GetTicks() - seen_at < RESIZE_SETTLE_MS) return;
    }
    if (!aspect) aspect = clamp_aspect((float)w / (float)h);
    deferred = !now && s_aspect && fabsf(aspect - s_aspect) > 1e-4f &&
               s_overlay.hold_aspect && s_overlay.hold_aspect();
    if (deferred) aspect = s_aspect;
    if (e && atof(e) >= 0.5 && atof(e) <= 8.0) {
        scale = (float)atof(e);
    } else {
        const char *ss = getenv("RECOMP_SUPERSAMPLE");
        int n = ss ? atoi(ss) : 2;
        float fit_h = (float)h < (float)w / aspect ? (float)h : (float)w / aspect;
        if (n < 1) n = 1;
        if (n > 4) n = 4;
        scale = fit_h / (float)GUEST_H * (float)n;
        if (scale < 1.0f) scale = 1.0f;
        if (scale > 8.0f) scale = 8.0f;
    }
    if (!deferred) { done_w = w; done_h = h; }
    if (!now && fabsf(scale - s_scale) < 1e-3f && fabsf(aspect - s_aspect) < 1e-4f)
        return;
    if (!now) {
        flush_batch();
        rec_invalidate();
        for (i = 0; i < MAX_SURFACES; i++)
            if (s_surf[i].tex) surface_release(&s_surf[i]);
        for (i = 0; i < MAX_DEPTHS; i++)
            depth_release(&s_depth[i]);
        s_shown = NULL;
    }
    s_scale = scale;
    s_aspect = aspect;
    fprintf(stderr, "[SDLGPU] rendering %ux%u (window %ux%u, aspect %.3f)\n",
            (uint32_t)(GUEST_W * s_scale * widen() + 0.5f), (uint32_t)(GUEST_H * s_scale + 0.5f),
            w, h, aspect);
    fflush(stderr);
}

static Surface *scan_surface(uint32_t va, uint32_t pitch)
{
    /* The size the title gave AvSetDisplayMode, when that scanout has this
     * flip's pitch. Otherwise a 640x480 display is guessed from the pitch, and
     * each distinct address (first 16) is logged so a wrong guess shows up. */
    static uint32_t guessed[16];
    static unsigned guessed_n;
    uint32_t bpp, w, h, mpitch;
    Surface *s = surface_find(phys(va));
    if (!(xbox_GetDisplayMode(&mpitch, &bpp, &w, &h) && mpitch == pitch)) {
        bpp = pitch >= 640 * 4 ? 4 : 2;
        w = pitch / bpp; h = 480;
        if (w > 640) w = 640;
        if (!s) {
            unsigned i;
            for (i = 0; i < guessed_n && guessed[i] != va; i++) ;
            if (i == guessed_n && guessed_n < 16) {
                guessed[guessed_n++] = va;
                fprintf(stderr, "[SCAN_GUESS] addr=%08X phys=%08X pitch=%u guessed=%ux%u bpp=%u (no surface at address)\n",
                        va, phys(va), pitch, w, h, bpp);
                fflush(stderr);
            }
        }
    }
    if (!s || s->pitch != pitch) {
        s_aa_x = s_aa_y = 1;            /* what is scanned out has one sample a pixel; a draw binds its own */
        s = surface_get(va, pitch, bpp == 4 ? 0x5 : 0x3, w, h, 0);
    }
    if (s) surface_sync(s, 1);
    return s;
}

/* ------------------------------------------------------ frame interpolation */

/* nv2a_d3d_interp_frame shows a frame between the title's last two. While it
 * is in use every pass of the title's frame is kept as it is submitted (its
 * ops, uniform data and a GPU copy of its vertices and indices). At the flip,
 * each set of vertex-program constants is paired with the one that drew the
 * same thing a frame earlier. A frame in between is the kept passes drawn
 * again with constants part way between the two, into stand-in targets, so the
 * title's own surfaces, read-backs and guest memory are never touched: the
 * game cannot tell. Passes that nothing moving feeds are not drawn again; the
 * title's own result is used for them. */

enum { R_PASS, R_COPY, R_MIPS, R_HOST, R_MIP_BLIT };
typedef struct {
    uint8_t kind, color_clear, depth_clear;
    SDL_GPUTexture *color, *depth;      /* COPY: destination, source. MIPS: color */
    SDL_FColor clear_color;
    size_t op0, nops;
    uint32_t a, b, w, h;                /* COPY or MIP_BLIT: destination level, source level, destination size */
    uint32_t source_w, source_h;         /* MIP_BLIT source size */
    SDL_Rect part;                      /* COPY: what of it a replay has to copy (rec_trim) */
    uint8_t over;                       /* COPY: nothing its destination held stays */
    uint8_t unseen;                     /* nothing of it reaches the picture (rec_unseen) */
    int (*draw)(const NvHostTarget *, void *);
    size_t user;                        /* HOST: its argument, in the arena */
    NvHostTarget ht;
} RecItem;

#define CSET_FLOATS (192 * 4)
#define FLARE_CAMERA 96                 /* the title's camera: x, y, z, w rows in the constants */
#define CAMERA_ROWS 16                  /* these and what else goes by the camera: its axes, the fog */
/* One push of the 192 vertex-program constants: `op` in ops, `cur` in the
 * arena; `adj` in adj[] is what to blend from (the paired set of the frame
 * before, with elements that jumped replaced by this frame's). */
typedef struct { size_t op, adj; uint32_t cur, draw0, ndraw; float bend[CAMERA_ROWS]; uint64_t key[3]; int32_t partner; uint8_t reads[CSET_FLOATS / 4], keyed, lerp, paired, moved, refused; } CSet;
/* One draw's vertex bytes: `cur` in vmem (a CPU copy), `gpu` in vbuf, `ubc` its layout in the arena; `prev`
 * in vmem the same draw's bytes a frame earlier, when they changed and can be blended. */
typedef struct { uint64_t key; uint32_t cur, gpu, len, hash, ubc, prev; int32_t set; uint8_t blend, pin, same, solid, still; } VDraw;

/* A thing placed by its draw's fixed attribute values (three rows of a matrix from `row` on), and where it was. */
typedef struct { uint32_t ubc, row; float was[12]; } Placed;
/* A draw (`op`) and its pixel constants in the arena; one whose colours differed the frame before: those too. */
typedef struct { size_t op; uint32_t ps; } SetDraw;
typedef struct { size_t op; uint32_t ps; PSConsts was; } Shade;

typedef struct {
    RecItem *items; size_t nitems, items_cap;
    Op *ops; size_t nops, ops_cap;
    uint8_t *arena; size_t arena_len, arena_cap;
    SDL_GPUBuffer *vbuf, *ibuf;
    uint32_t vcap, icap, vpos, ipos, vserial, iserial;
    int64_t dv, di;                     /* kept offset - ring offset, this command buffer */
    int vfresh, ifresh;
    CSet *sets; size_t nsets, sets_cap;
    Placed *placed; size_t nplaced, placed_cap;     /* in the order they are drawn */
    SetDraw *draws; size_t ndraws, draws_cap;       /* those of each set together */
    Shade *shades; size_t nshades, shades_cap;      /* in the order they are drawn */
    float *adj; size_t adj_cap;
    Surface final;                      /* the flipped surface, its texture a snapshot */
    int valid, bad, cut;                /* cut: the camera cut to it (rec_pair): nothing blends */
    int64_t t_frame, period;            /* when its step began; time since the frame before */
    uint32_t stat_lerp, stat_paired, stat_vblend, vwhy[5];   /* vwhy: s_vwhy of this frame (diagnostic) */
    uint8_t *vmem; size_t vmem_len, vmem_cap;
    VDraw *vd; size_t nvd, vd_cap;
} Rec;
/* Three records: the pair being shown, the next pair (kept once its frame flips, shown once the display
 * moment reaches it) and the frame being kept now. */
#define REC_N 3
static Rec s_rec[REC_N];
/* Why frames were not made, for RECOMP_INTERP_TRACE: none kept, (unused), movie, too old, replay failed,
 * present failed; then why a kept frame was dropped: bad record, no surface. */
static unsigned s_why[8];
#define WHY(i) (s_why[i]++)
static int s_rec_w, s_rec_last = -1, s_rec_act = -1, s_rec_pend = -1;
static SDL_AtomicInt s_self_paced;      /* frames in between are being shown without being asked for (interp_due) */
static int s_match = -1;                /* the kept frame being matched with the one before it (match_run) */
static void match_take(int wait);
static int64_t s_flip_lat;              /* how long after its step began a frame flips, peak held */
static int64_t s_late_avg;              /* how long after it was due a step begins, a running average */
static int64_t s_flip_avg;              /* the same, a running average (interp_budget) */
/* What a frame in between costs, on average: a whole frame drawn again, at the render scale and MSAA. */
static int64_t s_interp_cost;
static int64_t s_moment;                /* the last moment shown: frames never go back */
static int64_t s_flip_moment;           /* when the step of the title's newest frame began */
static int64_t s_interp_shown;          /* when the window last got a frame in between */

/* No pair to show for a moment (a step not kept): the last image stays up. The title's newest frame shown
 * instead is a step ahead, and the next frame in between went back: a jump forth and back at every late step. */
static int interp_holding(void)
{
    return s_interp_shown && qpc() - s_interp_shown < qpf() / 8;
}
static uint32_t s_rec_vwant = 16u << 20, s_rec_iwant = 8u << 20;

static void *rec_grow(void *p, size_t *cap, size_t need, size_t elem)
{
    size_t c = *cap ? *cap : 256;
    void *n;
    if (need <= *cap) return p;
    while (c < need) c *= 2;
    n = realloc(p, c * elem);
    if (n) *cap = c;
    return n;
}

/* Images in between have a thread of their own (show_run): made on the drawing thread, they took a third of its time,
 * and the title's steps waited for it. s_show_lock guards all the two share: the kept frames, stand-ins and snapshots,
 * the last image, the window's. The drawing thread holds it for a flip and to show anything itself, the image thread
 * for one image, submitted before it lets go: what a flip then overwrites comes after it on the GPU too. */
static SDL_Mutex *s_show_lock;          /* recursive; NULL: no image thread */
static SDL_AtomicInt s_show_want;       /* the drawing thread is waiting for it: no new image first */
static SDL_AtomicInt s_movie;           /* a movie is on screen, as the drawing thread last saw */
static SDL_AtomicInt s_host_ui;         /* the host's own UI is open: the drawing thread, the window's, shows the images */

static void show_lock(void)
{
    if (!s_show_lock) return;
    SDL_SetAtomicInt(&s_show_want, 1);
    SDL_LockMutex(s_show_lock);
    SDL_SetAtomicInt(&s_show_want, 0);
}

static void show_unlock(void) { if (s_show_lock) SDL_UnlockMutex(s_show_lock); }

static void rec_invalidate(void)
{
    int i;
    if (!s_show_thread) show_lock();
    match_take(1);
    SDL_SetAtomicInt(&s_self_paced, 0);
    for (i = 0; i < REC_N; i++) s_rec[i].valid = 0;
    s_rec[s_rec_w].bad = 1;
    s_rec_last = s_rec_act = s_rec_pend = -1;
    if (!s_show_thread) show_unlock();
}

/* Room for a draw's vertex bytes in the kept frame's CPU copy; NULL if there is none. */
static uint8_t *rec_reserve_vertices(uint32_t bytes, uint32_t *offset)
{
    Rec *r = &s_rec[s_rec_w];
    size_t at = (r->vmem_len + 15) & ~(size_t)15;
    void *n;
    if (r->bad || !bytes) return NULL;
    if (!(n = rec_grow(r->vmem, &r->vmem_cap, at + bytes, 1))) { r->bad = 1; return NULL; }
    r->vmem = (uint8_t *)n;
    r->vmem_len = at + bytes;
    *offset = (uint32_t)at;
    return r->vmem + at;
}

static const uint8_t *rec_vertices(uint32_t offset) { return s_rec[s_rec_w].vmem + offset; }

static RecItem *rec_item(Rec *r, int kind)
{
    RecItem *it = (RecItem *)rec_grow(r->items, &r->items_cap, r->nitems + 1, sizeof *it);
    if (!it) { r->bad = 1; return NULL; }
    r->items = it;
    it = &r->items[r->nitems++];
    memset(it, 0, sizeof *it);
    it->kind = (uint8_t)kind;
    return it;
}

/* The open batch's vertex and index bytes, copied on the GPU beside the kept frame's. */
static void rec_data(SDL_GPUCopyPass *cp)
{
    Rec *r = &s_rec[s_rec_w];
    if (r->bad) return;
    if (s_b.v1 > s_b.v0) {
        SDL_GPUBufferLocation from = { s_vbuf, s_b.v0 }, to = { r->vbuf, 0 };
        if (r->vserial != s_cmd_serial) { r->vserial = s_cmd_serial; r->dv = (int64_t)r->vpos - (int64_t)s_b.v0; }
        if ((int64_t)s_b.v1 + r->dv > (int64_t)r->vcap) {
            if (s_rec_vwant < (256u << 20)) s_rec_vwant *= 2;
            r->bad = 1;
            return;
        }
        to.offset = (Uint32)((int64_t)s_b.v0 + r->dv);
        SDL_CopyGPUBufferToBuffer(cp, &from, &to, s_b.v1 - s_b.v0, r->vfresh != 0);
        r->vfresh = 0;
        r->vpos = (uint32_t)((int64_t)s_b.v1 + r->dv);
    }
    if (s_b.i1 > s_b.i0) {
        SDL_GPUBufferLocation from = { s_ibuf, s_b.i0 }, to = { r->ibuf, 0 };
        if (r->iserial != s_cmd_serial) { r->iserial = s_cmd_serial; r->di = (int64_t)r->ipos - (int64_t)s_b.i0; }
        if ((int64_t)s_b.i1 + r->di > (int64_t)r->icap) {
            if (s_rec_iwant < (128u << 20)) s_rec_iwant *= 2;
            r->bad = 1;
            return;
        }
        to.offset = (Uint32)((int64_t)s_b.i0 + r->di);
        SDL_CopyGPUBufferToBuffer(cp, &from, &to, s_b.i1 - s_b.i0, r->ifresh != 0);
        r->ifresh = 0;
        r->ipos = (uint32_t)((int64_t)s_b.i1 + r->di);
    }
}

/* The open batch as a kept pass: its ops and uniform data, with the offsets
 * its draws hold moved to where rec_data put their bytes. */
static void rec_pass(void)
{
    Rec *r = &s_rec[s_rec_w];
    RecItem *it;
    size_t i, a0 = (r->arena_len + 15) & ~(size_t)15;
    int ub = 0;
    void *n;
    if (r->bad) return;
    if (!(n = rec_grow(r->ops, &r->ops_cap, r->nops + s_b.nops + 1, sizeof *r->ops))) { r->bad = 1; return; }
    r->ops = (Op *)n;
    if (!(n = rec_grow(r->arena, &r->arena_cap, a0 + s_b.arena_len + 16, 1))) { r->bad = 1; return; }
    r->arena = (uint8_t *)n;
    if (!(it = rec_item(r, R_PASS))) return;
    if (s_b.arena_len) memcpy(r->arena + a0, s_b.arena, s_b.arena_len);
    if (s_b.nops) memcpy(r->ops + r->nops, s_b.ops, s_b.nops * sizeof *r->ops);
    for (i = 0; i < s_b.nops; i++) {
        Op *o = &r->ops[r->nops + i];
        switch (o->kind) {
        case OP_PIPE:
            ub = o->a != 0;
            break;
        case OP_VUNI:
            o->a += (uint32_t)a0;
            if (ub && o->slot == 0 && o->b == sizeof(UbConsts)) {
                UbConsts *u = (UbConsts *)(r->arena + o->a);
                uint32_t k;
                if (r->vserial != s_cmd_serial) { r->bad = 1; return; }
                for (k = 0; k < 16; k++)
                    if (u->at[k][3] && u->at[k][2] != 0xFF) u->at[k][0] = (uint32_t)((int64_t)u->at[k][0] + r->dv);
                if (u->info[2] != 0xFFFFFFFFu) u->info[2] = (uint32_t)((int64_t)u->info[2] + r->dv);
            }
            break;
        case OP_FUNI:
        case OP_SAMPLERS:
            o->a += (uint32_t)a0;
            break;
        case OP_DRAWI:
            if (ub) {
                if (r->iserial != s_cmd_serial || (o->vlen && r->vserial != s_cmd_serial)) { r->bad = 1; return; }
                o->b = (uint32_t)((int64_t)o->b + r->di / 4);
                if (o->vlen) o->vstart = (uint32_t)((int64_t)o->vstart + r->dv);
            }
            break;
        default:
            break;
        }
    }
    it->color = s_b.color;
    it->depth = s_b.depth;
    it->color_clear = (uint8_t)(s_b.color_clear != 0);
    it->depth_clear = (uint8_t)(s_b.depth_clear != 0);
    it->clear_color = s_b.clear_color;
    it->op0 = r->nops;
    it->nops = s_b.nops;
    r->nops += s_b.nops;
    r->arena_len = a0 + s_b.arena_len;
}

static void rec_copy(SDL_GPUTexture *dst, uint32_t dst_level, SDL_GPUTexture *src,
                     uint32_t src_level, uint32_t w, uint32_t h)
{
    RecItem *it = rec_item(&s_rec[s_rec_w], R_COPY);
    const TexDesc *d = texdesc_find(dst);
    if (!it) return;
    it->over = d && !dst_level && w == d->ci.width && h == d->ci.height && d->ci.num_levels == 1;
    it->color = dst; it->depth = src;
    it->a = dst_level; it->b = src_level; it->w = w; it->h = h;
    it->part = (SDL_Rect){0, 0, (int)w, (int)h};
}

static void rec_mip_blit(const SDL_GPUBlitInfo *blit)
{
    RecItem *it = rec_item(&s_rec[s_rec_w], R_MIP_BLIT);
    if (!it) return;
    it->color = blit->destination.texture;
    it->depth = blit->source.texture;
    it->a = blit->destination.mip_level;
    it->b = blit->source.mip_level;
    it->w = blit->destination.w;
    it->h = blit->destination.h;
    it->source_w = blit->source.w;
    it->source_h = blit->source.h;
}

static void rec_mips(SDL_GPUTexture *tex)
{
    RecItem *it = rec_item(&s_rec[s_rec_w], R_MIPS);
    const TexDesc *d = texdesc_find(tex);
    if (!it) return;
    it->color = tex;
    if (it > s_rec[s_rec_w].items && it[-1].kind == R_COPY && it[-1].color == tex && !it[-1].a && d &&
        it[-1].w == d->ci.width && it[-1].h == d->ci.height) it[-1].over = 1;       /* these are its other levels */
}

static void rec_host(int (*draw)(const NvHostTarget *, void *), const void *user, size_t bytes)
{
    Rec *r = &s_rec[s_rec_w];
    size_t a0 = (r->arena_len + 15) & ~(size_t)15;
    void *n = rec_grow(r->arena, &r->arena_cap, a0 + bytes + 16, 1);
    RecItem *it;
    if (!n) { r->bad = 1; return; }
    r->arena = (uint8_t *)n;
    if (!(it = rec_item(r, R_HOST))) return;
    memcpy(r->arena + a0, user, bytes);
    r->arena_len = a0 + bytes;
    it->draw = draw;
    it->user = a0;
    it->ht = s_host_target;
}

static SDL_GPUBuffer *rec_buffer(SDL_GPUBufferUsageFlags usage, uint32_t size)
{
    SDL_GPUBufferCreateInfo b;
    memset(&b, 0, sizeof b);
    b.usage = usage;
    b.size = size;
    return SDL_CreateGPUBuffer(s_dev, &b);
}

/* After a flip: keep the next frame in the record not being shown. */
static void rec_begin(void)
{
    Rec *r;
    for (s_rec_w = 0; s_rec_w == s_rec_act || s_rec_w == s_rec_pend || s_rec_w == s_match; s_rec_w++) ;
    r = &s_rec[s_rec_w];
    r->nitems = r->nops = r->nsets = r->nvd = 0;
    r->vmem_len = 0;
    r->arena_len = 0;
    r->vpos = r->ipos = r->vserial = r->iserial = 0;
    r->valid = r->bad = 0;
    r->vfresh = r->ifresh = 1;
    s_rec_live = SDL_GetAtomicInt(&s_interp_on) != 0;
    if (s_rec_live && s_interp_off_until && qpc() < s_interp_off_until) {   /* paused: frames repeat */
        if (s_rec_act >= 0 || s_match >= 0) rec_invalidate();
        s_rec_live = 0;
    }
    {   /* Behind (a whole step and more: catching up after a load): the frame is not kept. Nothing is
         * shown until the title catches up (interp_budget), and keeping one (every target copied, its draws
         * paired) slowed the catch-up steps: a race start dropped more time and played out differently. */
        int64_t tick, step;
        SDL_LockSpinlock(&s_tick_lock);
        tick = s_tick_qpc;
        step = s_step_qpc;
        SDL_UnlockSpinlock(&s_tick_lock);
        if (s_rec_live && step && qpc() >= tick + 2 * step_slack(step)) s_rec_live = 0;
    }
    {   /* Nor for a second after a hitch (a flip more than 133 ms after the one before: a load). The title is
         * about to catch up, and keeping the first frames of a new scene (every target copied, its draws
         * paired) held its first catch-up step to 73-90 ms instead of 28: the clock dropped more and a race
         * start played out differently from the mod off. */
        static int64_t prev;
        static int settle;
        int64_t now = qpc(), tick, step;
        if (prev && now - prev > qpf() * 2 / 15) settle = 30;
        prev = now;
        if (settle) { settle--; s_rec_live = 0; }
        /* Stand-ins still to make: one now if the title is well within its step, and no frame kept until all
         * are made (a kept frame would make them all at its flip). */
        SDL_LockSpinlock(&s_tick_lock);
        tick = s_tick_qpc;
        step = s_step_qpc;
        SDL_UnlockSpinlock(&s_tick_lock);
        {   /* calm: a quarter of a step or more before the next is due; after 60 flips without one, regardless */
            static int waited;
            int calm = !settle && (!step || now + step / 4 <= tick + step);
            if (s_prewarm_n && !calm && ++waited >= 60) calm = 1;
            if (calm) waited = 0;
            if (interp_prewarm_step(calm)) s_rec_live = 0;
        }
    }
    /* Not keeping this frame: the frames kept before go too. Held while none were kept (a load, catching up),
     * they were replayed later naming textures the title had released by then: a replay stopped half way and
     * the renderer crashed. */
    if (!s_rec_live && SDL_GetAtomicInt(&s_interp_on) && (s_rec_act >= 0 || s_match >= 0)) rec_invalidate();
    if (!s_rec_live) return;
    s_rec_begun = qpc();
    if (r->vbuf && r->vcap != s_rec_vwant) { SDL_ReleaseGPUBuffer(s_dev, r->vbuf); r->vbuf = NULL; }
    if (r->ibuf && r->icap != s_rec_iwant) { SDL_ReleaseGPUBuffer(s_dev, r->ibuf); r->ibuf = NULL; }
    if (!r->vbuf) { r->vbuf = rec_buffer(SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, s_rec_vwant); r->vcap = s_rec_vwant; INTERP_ALLOC("vertex buffer"); }
    if (!r->ibuf) { r->ibuf = rec_buffer(SDL_GPU_BUFFERUSAGE_INDEX, s_rec_iwant); r->icap = s_rec_iwant; }
    if (!r->vbuf || !r->ibuf) { fail("interpolation buffers"); s_rec_live = 0; }
}

/* Mixes data (whole 32-bit words) into a key: only ever compared with others of the same run. */
static uint64_t key_mix(uint64_t h, const void *data, size_t bytes)
{
    const uint8_t *p = (const uint8_t *)data;
    for (; bytes >= 4; bytes -= 4, p += 4) {
        uint32_t w;
        memcpy(&w, p, 4);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return h;
}

/* Sorts idx[0..n) by the 64-bit key at key0 + index * stride, then by the index; 0 without memory. */
static int sort_by_key(uint32_t *idx, size_t n, const void *key0, size_t stride)
{
    typedef struct { uint64_t key; uint32_t i; } Keyed;
    static Keyed *buf;
    static size_t cap;
    Keyed *a, *b;
    size_t i, j, w;
    void *g = rec_grow(buf, &cap, 2 * n + 2, sizeof *buf);
    if (!g) return 0;
    buf = a = (Keyed *)g;
    b = a + n;
#define BEFORE(x, y) ((x).key < (y).key || ((x).key == (y).key && (x).i < (y).i))
    for (i = 0; i < n; i++) {       /* runs of 8 by insertion, then merged */
        Keyed k;
        memcpy(&k.key, (const uint8_t *)key0 + idx[i] * stride, 8);
        k.i = idx[i];
        for (j = i; j & 7 && BEFORE(k, a[j - 1]); j--) a[j] = a[j - 1];
        a[j] = k;
    }
    for (w = 8; w < n; w *= 2) {
        Keyed *t = a;
        for (i = 0; i < n; i += 2 * w) {
            size_t l = i, m = i + w < n ? i + w : n, r = m, e = i + 2 * w < n ? i + 2 * w : n;
            for (j = i; j < e; j++) b[j] = l < m && (r == e || BEFORE(a[l], a[r])) ? a[l++] : a[r++];
        }
        a = b;
        b = t;
    }
#undef BEFORE
    for (i = 0; i < n; i++) idx[i] = a[i].i;
    return 1;
}

/* Of four floats by their bits, eight bytes at a time. */
static uint64_t fnv32x4(const float *v)
{
    uint64_t a[2];
    memcpy(a, v, 16);
    a[0] = (a[0] ^ (a[1] * 0x9E3779B97F4A7C15ull)) * 0xD6E8FEB86659FD93ull;
    return (a[0] ^ a[0] >> 32) * 0xD6E8FEB86659FD93ull;
}

#define IS_CONST(mux) (((mux) & 3) != 1 && ((mux) & 3) != 2)
/* What the address register holds after the ARL at slot, over the draw's vertices: marked in at0[]. Worked out for
 * one byte of the vertex times a constant (which of the parts' matrices a vertex takes); 0 if it is anything else. */
static int program_a0(const uint32_t (*prog)[4], uint32_t start, uint32_t slot, const float *consts,
                      const UbConsts *u, const Op *o, const uint8_t *verts, uint8_t at0[CSET_FLOATS / 4])
{
    const uint32_t *ins = prog[slot];
    uint32_t reg = ins[2] >> 28, comp = (ins[1] >> 6) & 3, in, swz_v, swz_c, k, at;
    uint8_t held[256] = { 0 };          /* the byte's values among the vertices */
    float scale;
    if (((ins[2] >> 26) & 3) != 1 || (ins[1] >> 8 & 1) || !verts) return 0;
    for (;;) {                                                  /* what last wrote its operand */
        uint32_t mac, ilu;
        if (slot-- == start) return 0;
        ins = prog[slot];
        mac = (ins[1] >> 21) & 15; ilu = (ins[1] >> 25) & 7;
        if (ilu && (mac ? 1 : (ins[3] >> 20) & 15) == reg && (ins[3] >> 16 & 8 >> comp)) return 0;
        if (!mac || ((ins[3] >> 20) & 15) != reg || !(ins[3] >> 24 & 8 >> comp)) continue;
        if (mac != 2 || (ins[1] >> 8 & 1) || (ins[2] >> 25 & 1) || (ins[3] >> 1 & 1)) return 0;
        break;
    }
    if (((ins[2] >> 26) & 3) == 2 && IS_CONST(ins[2] >> 11)) { swz_v = ins[1]; swz_c = ins[2] >> 17; }
    else if (((ins[2] >> 11) & 3) == 2 && IS_CONST(ins[2] >> 26)) { swz_v = ins[2] >> 17; swz_c = ins[1]; }
    else return 0;
    in = (ins[1] >> 9) & 15;
    k = (ins[1] >> 13) & 255;
    if (k >= CSET_FLOATS / 4) return 0;
    scale = consts[4 * k + (swz_c >> (6 - 2 * comp) & 3)] / 255.0f;
    k = swz_v >> (6 - 2 * comp) & 3;
    if (!u->at[in][1] || (u->at[in][2] != 0 && u->at[in][2] != 4)) return 0;    /* a colour or bytes */
    if (u->at[in][2] == 0 && k < 3) k = 2 - k;                                  /* a colour is stored b, g, r, a */
    memset(at0, 0, CSET_FLOATS / 4);
    for (at = u->at[in][0] - o->vstart + k; at < o->vlen; at += u->at[in][1]) held[verts[at]] = 1;
    for (k = 0; k < 256; k++) {
        float a;
        if (!held[k]) continue;
        a = floorf((float)k * scale + 0.001f);
        if (a >= 0 && a < CSET_FLOATS / 4) at0[(int)a] = 1;
    }
    return 1;
}

/* Marks in reads[] the constants a draw uses: of each instruction's one constant, if an operand its operations take
 * is it (nv2a_vertex.hlsl). By address register, the ones its vertices lead to, or that and all after. The rest of
 * the 192 are leftovers of what was drawn before: a car whose own did not change looked like another object when
 * the car drawn before it was another one, and was shown a step ahead, away from its brake lights and wheels. */
static void program_reads(const Rec *r, const Op *prog_op, const UbConsts *u, const Op *o, CSet *c)
{
    const uint32_t (*prog)[4] = (const uint32_t (*)[4])(r->arena + prog_op->a);
    const float *consts = (const float *)(r->arena + c->cur);
    uint8_t at0[CSET_FLOATS / 4] = { 1 };
    uint32_t slot, k;
    int known = 1;
    for (slot = u->info[0]; slot < NV_VSH_SLOTS; slot++) {
        const uint32_t *ins = prog[slot];
        uint32_t mac = (ins[1] >> 21) & 15, ilu = (ins[1] >> 25) & 7, n = (ins[1] >> 13) & 255;
        int a = mac != 0, b = mac == 2 || (mac >= 4 && mac <= 12), d = ilu || mac == 3 || mac == 4;
        if ((a && IS_CONST(ins[2] >> 26)) || (b && IS_CONST(ins[2] >> 11)) || (d && IS_CONST(ins[3] >> 28))) {
            int by_a0 = ins[3] >> 1 & 1;
            if (n >= CSET_FLOATS / 4) n = 0;
            if (!by_a0) c->reads[n] = 1;
            else for (k = n; k < CSET_FLOATS / 4; k++) c->reads[k] |= !known || at0[k - n];
        }
        if (mac == 13) known = program_a0(prog, u->info[0], slot, consts, u, o, o->vlen ? r->vmem + o->vcpu : NULL, at0);
        if (ins[3] & 1) break;
    }
}
#undef IS_CONST

/* Every push of vertex-program constants in the frame, with a key for what its first draw draws: the
 * pipeline, the textures, the vertex layout, the index count and the target. Not the program or the
 * constants themselves: those are what changes. */
/* Which player's part of a split screen a draw is for, by its scissor: 0 when that is no half or quarter. All of
 * them draw the same things: with two cars side by side, one player's view was paired with the other's, and every
 * second image was seen from between the two cameras. */
static uint32_t draw_view(const Op *o)
{
    uint32_t x = fabsf(o->sc.w * 2 - o->vp.w) <= 4 ? 1 + (o->sc.x > 0) : 0;
    uint32_t y = fabsf(o->sc.h * 2 - o->vp.h) <= 4 ? 1 + (o->sc.y > 0) : 0;
    return x + 3 * y;
}

static void rec_sets(Rec *r)
{
    size_t n, i;
    uint32_t ps = 0;            /* the arena starts with other things: 0 is none */
    r->ndraws = 0;
    for (n = 0; n < r->nitems; n++) {
        const RecItem *it = &r->items[n];
        const Op *samp = NULL, *ubc = NULL, *pipe = NULL, *prog = NULL;
        size_t open = (size_t)-1, last = (size_t)-1;   /* last: the set the next draws use */
        int ub = 0;
        if (it->kind != R_PASS) continue;
        for (i = 0; i < it->nops; i++) {
            const Op *o = &r->ops[it->op0 + i];
            if (o->kind == OP_PIPE) { ub = o->a != 0; pipe = o; }
            else if (o->kind == OP_SAMPLERS) samp = o;
            else if (o->kind == OP_VUNI && ub && o->slot == 0 && o->b == sizeof(UbConsts)) ubc = o;
            else if (o->kind == OP_VUNI && ub && o->slot == 2 && o->b == NV_VSH_SLOTS * 16) prog = o;
            else if (o->kind == OP_VUNI && ub && o->slot == 3 && o->b == CSET_FLOATS * 4) {
                void *g = rec_grow(r->sets, &r->sets_cap, r->nsets + 1, sizeof *r->sets);
                if (!g) { r->bad = 1; return; }
                r->sets = (CSet *)g;
                open = last = r->nsets++;
                memset(&r->sets[open], 0, sizeof *r->sets);
                r->sets[open].op = it->op0 + i;
                r->sets[open].cur = o->a;
                r->sets[open].draw0 = (uint32_t)r->ndraws;
            }
            if (o->kind == OP_FUNI && ub && o->slot == 1 && o->b == sizeof(PSConsts)) ps = o->a;
            if (o->kind == OP_DRAWI && ub && last != (size_t)-1 && ps) {
                void *g = rec_grow(r->draws, &r->draws_cap, r->ndraws + 1, sizeof *r->draws);
                if (!g) { r->bad = 1; return; }
                r->draws = (SetDraw *)g;
                r->draws[r->ndraws].op = it->op0 + i;
                r->draws[r->ndraws++].ps = ps;
                r->sets[last].ndraw++;
            }
            if (o->kind == OP_DRAWI && ub && last != (size_t)-1) {
                const UbConsts *u = ubc ? (const UbConsts *)(r->arena + ubc->a) : NULL;
                if (!prog || !u) memset(r->sets[last].reads, 1, CSET_FLOATS / 4);
                else if (u->info[1]) program_reads(r, prog, u, o, &r->sets[last]);
                memset(r->sets[last].reads + FLARE_CAMERA, 1, 4);       /* lights_blend looks there */
            }
            if (o->kind == OP_DRAWI && ub && open != (size_t)-1) {
                uint64_t h = 0xCBF29CE484222325ull, layout = h;
                uint32_t view = draw_view(o);
                h = key_mix(h, &it->color, sizeof it->color);
                if (pipe) h = key_mix(h, &pipe->pipe, sizeof pipe->pipe);
                if (samp) {
                    const SDL_GPUTextureSamplerBinding *b = (const SDL_GPUTextureSamplerBinding *)(r->arena + samp->a);
                    uint32_t k;
                    for (k = 0; k < samp->b && k < 4; k++) h = key_mix(h, &b[k].texture, sizeof b[k].texture);
                }
                if (ubc) {
                    const UbConsts *u = (const UbConsts *)(r->arena + ubc->a);
                    uint32_t k;
                    for (k = 0; k < 16; k++) { h = key_mix(h, &u->at[k][1], 12); layout = key_mix(layout, &u->at[k][1], 12); }
                }
                h = key_mix(h, &view, sizeof view);
                layout = key_mix(layout, &view, sizeof view);
                r->sets[open].key[0] = key_mix(h, &o->a, sizeof o->a);
                r->sets[open].key[1] = h;               /* without the count: geometry culled differently */
                r->sets[open].key[2] = key_mix(layout, &o->a, sizeof o->a);     /* drawn with other textures: a car's all change at once */
                r->sets[open].keyed = 1;
                open = (size_t)-1;
            }
            if (o->kind == OP_DRAWI && ub && o->vlen && ubc) {
                const UbConsts *u = (const UbConsts *)(r->arena + ubc->a);
                uint64_t h = 0x84222325CBF29CE4ull;
                VDraw *v;
                void *g = rec_grow(r->vd, &r->vd_cap, r->nvd + 1, sizeof *r->vd);
                uint32_t k;
                if (!g) { r->bad = 1; return; }
                r->vd = (VDraw *)g;
                uint32_t view = draw_view(o);
                h = key_mix(h, &o->a, sizeof o->a);
                h = key_mix(h, &view, sizeof view);
                h = key_mix(h, &o->vlen, sizeof o->vlen);
                h = key_mix(h, &it->color, sizeof it->color);
                if (pipe) h = key_mix(h, &pipe->pipe, sizeof pipe->pipe);
                if (samp) {
                    const SDL_GPUTextureSamplerBinding *b = (const SDL_GPUTextureSamplerBinding *)(r->arena + samp->a);
                    for (k = 0; k < samp->b && k < 4; k++) h = key_mix(h, &b[k].texture, sizeof b[k].texture);
                }
                for (k = 0; k < 16; k++) {
                    uint32_t rel = u->at[k][0] - o->vstart;
                    h = key_mix(h, &u->at[k][1], 12);
                    if (u->at[k][3] && u->at[k][2] != 0xFF) h = key_mix(h, &rel, 4);
                }
                v = &r->vd[r->nvd++];
                memset(v, 0, sizeof *v);
                v->key = h;
                v->cur = o->vcpu;
                v->gpu = o->vstart;
                v->len = o->vlen;
                v->hash = o->c;
                v->ubc = ubc->a;
                v->set = (int32_t)last;
                v->pin = o->pin;
                v->still = o->still;
            }
        }
    }
}

/* A frame's keyed sets, in order of their key `pass`. */
static uint32_t *set_order(const Rec *r, int pass, uint32_t **keep, size_t *cap, size_t *count)
{
    size_t i, n = 0;
    void *g = rec_grow(*keep, cap, r->nsets + 1, sizeof **keep);
    if (!g) return NULL;
    *keep = (uint32_t *)g;
    for (i = 0; i < r->nsets; i++)
        if (r->sets[i].keyed) (*keep)[n++] = (uint32_t)i;
    if (n && !sort_by_key(*keep, n, &r->sets[0].key[pass], sizeof *r->sets)) return NULL;
    *count = n;
    return *keep;
}

/* How many sets each register jumped in to the same value this frame, less those with another (rec_pair's cut
 * test): the camera's jumps alike in all of them, the places of different things paired by mistake do not. */
static int32_t s_reg_jumps[CSET_FLOATS / 4];
static float s_cut_prev[CSET_FLOATS / 4][4], s_cut_cur[CSET_FLOATS / 4][4];   /* diagnostic: a jump's values */
static uint8_t s_cut_part[CSET_FLOATS / 4];

static int row_unit(const float *row)
{
    return fabsf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2] - 1.0f) < 0.1f;
}

/* The point rows a, b and c (planes: x, y, z, offset) put at zero; 0 if they are too nearly parallel to say. */
static int rows_centre(const float *a, const float *b, const float *c, float out[3])
{
    double bc[3], ca[3], ab[3], det, size;
    int k;
#define CROSS(o, u, v) for (k = 0; k < 3; k++) o[k] = (double)u[(k + 1) % 3] * v[(k + 2) % 3] - (double)u[(k + 2) % 3] * v[(k + 1) % 3]
    CROSS(bc, b, c); CROSS(ca, c, a); CROSS(ab, a, b);
#undef CROSS
    det = a[0] * bc[0] + a[1] * bc[1] + a[2] * bc[2];
    size = sqrt(((double)a[0] * a[0] + (double)a[1] * a[1] + (double)a[2] * a[2]) * (bc[0] * bc[0] + bc[1] * bc[1] + bc[2] * bc[2]));
    if (!(fabs(det) > 0.1 * size) || !(size > 0)) return 0;
    for (k = 0; k < 3; k++) out[k] = (float)(-(a[3] * bc[k] + b[3] * ca[k] + c[3] * ab[k]) / det);
    return 1;
}

/* Whether the view register e is a row of stayed within 10 units between two frames' constants: its centre, from
 * that row and two of its neighbours. Far from the world's origin the offset alone does not say: a camera
 * knocked round by two degrees moved it by a hundred times its size, and the step was taken for a cut. */
static int view_near(const float *cur, const float *was, int e)
{
    int i, j, k;
    for (i = e - 12; i <= e + 12; i += 4)
        for (j = i + 4; j <= e + 12; j += 4) {
            float a[3], b[3], d = 0;
            if (i < 0 || i == e || j == e || j >= CSET_FLOATS) continue;
            if (!rows_centre(cur + e, cur + i, cur + j, a) || !rows_centre(was + e, was + i, was + j, b)) continue;
            for (k = 0; k < 3; k++) d += (a[k] - b[k]) * (a[k] - b[k]);
            return d <= 100.0f;
        }
    return 0;
}

/* Not a place: a colour, a direction, a strength; or a joint of a body, whose w goes with its turn. */
static int row_small(const float *row)
{
    return fabsf(row[0]) <= 2.5f && fabsf(row[1]) <= 2.5f && fabsf(row[2]) <= 2.5f && fabsf(row[3]) <= 2.5f;
}

/* What a row says of a place: 1, a scale along one axis and the place on it in w (an unturned model's matrix; the
 * camera's and a turned one's have more); 2, a point in xyz (w nothing; not a unit or a projection's row); 0, none. */
static int row_place(const float *row)
{
    float l = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
    if ((row[0] != 0.0f) + (row[1] != 0.0f) + (row[2] != 0.0f) == 1) return 1;
    return l > 4.0f && l < 1.0e10f && fabsf(row[3]) <= 1.0f ? 2 : 0;
}

/* Three rows of right angles: a turned thing's matrix. */
static int rows_turn(const float *a)
{
    const float *b = a + 4, *c = b + 4;
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    return row_unit(a) && row_unit(b) && row_unit(c) && fabsf(x * c[0] + y * c[1] + z * c[2]) >= 0.95f;
}

/* Whether the matrix of rows a (b the frame before, v0 the one before that if known) stands elsewhere than its
 * thing can have come to in a step: another car of the model, a length or more away. Blended, it flashed up
 * between the two. The place is w; of a view's matrix it is the centre, and the nearer of the two counts. */
static int turned_elsewhere(const float *a, const float *b, const float *v0)
{
    float d = 0, l = 0, p[3], q[3];
    int k;
    for (k = 0; k < 3; k++) {
        float v = v0 ? b[4 * k + 3] - v0[4 * k + 3] : 0.0f, off = a[4 * k + 3] - b[4 * k + 3] - v;
        d += off * off;
        l += v * v;
    }
    if (d <= (l > 0 ? 6.25f + 0.25f * l : 16.0f)) return 0;
    if (!rows_centre(a, a + 4, a + 8, p) || !rows_centre(b, b + 4, b + 8, q)) return 1;
    for (d = 0, k = 0; k < 3; k++) d += (p[k] - q[k]) * (p[k] - q[k]);
    return d > 100.0f;
}

/* Marks the rows that put something more than 10 units from where it was heading, by its move the step before (from
 * `before`, if known): not a thing that moved but the next of its kind. A tile of ground come into view as another
 * went out of it was drawn between the two places, over the road and the car's wheels. The rows beside one such are
 * the same thing's, however little they changed. */
static void other_place(const float *cur, const float *was, const float *before, const uint8_t *reads,
                        uint8_t other[CSET_FLOATS / 4])
{
    int k, n, c;
    memset(other, 0, CSET_FLOATS / 4);
    for (k = 0; k < CSET_FLOATS / 4; k++) {
        const float *a = cur + 4 * k, *b = was + 4 * k;
        int kind;
        float d = 0, l = 0;
        /* where it was, both steps: no move to judge */
        if (!reads[k] || (!memcmp(a, b, 16) && (!before || !memcmp(b, before + 4 * k, 16)) && a[3] - a[3] == 0.0f)) continue;
        kind = row_place(a);
        if (!kind) continue;
        if (row_place(b) != kind) {
            /* A model's matrix where another scale altogether was: the register held a light's colour a step before.
             * Blended, a new block of ground was drawn ten times its size for an image, over the sky and the road. */
            float la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
            if (kind == 1 && fabsf(a[3] - b[3]) > 10.0f && (la > 4.0f * lb || lb > 4.0f * la)) other[k] = 1;
            continue;
        }
        for (c = kind == 1 ? 3 : 0; c < (kind == 1 ? 4 : 3); c++) {
            float v = before ? b[c] - before[4 * k + c] : 0.0f, off = a[c] - b[c] - v;
            d += off * off;
            l += v * v;
        }
        if (sqrtf(d) <= 10.0f + 0.5f * sqrtf(l)) continue;
        for (n = k < 2 ? 0 : k - 2; n <= k + 2 && n < CSET_FLOATS / 4; n++)
            if (row_place(cur + 4 * n) == kind) other[n] = 1;
    }
    for (k = 0; k + 2 < CSET_FLOATS / 4; k++) {
        if (!reads[k] || !rows_turn(cur + 4 * k) || !rows_turn(was + 4 * k)) continue;
        if (turned_elsewhere(cur + 4 * k, was + 4 * k, before ? before + 4 * k : NULL)) memset(other + k, 1, 3);
        k += 2;
    }
}

/* Blend set c (this frame's constants `cur`) from its partner `best` (set bs of the frame before). */
static void pair_set(Rec *r, const Rec *p, size_t ci, const float *best, const CSet *bs, size_t *moved, size_t *refused)
{
    CSet *c = &r->sets[ci];
    const float *cur = (const float *)(r->arena + c->cur), *before = NULL;
    float *adj = r->adj + ci * CSET_FLOATS;
    int e, k, jumps = 0, differs = 0, snaps = 0;
    uint8_t snap[CSET_FLOATS / 4], turn[CSET_FLOATS / 4], other[CSET_FLOATS / 4];
    r->stat_paired++;
    c->paired = 1;
    c->partner = (int32_t)(bs - p->sets);
    /* The same values a step earlier still: what the partner was blended from (or the partner itself when it
     * did not change). */
    if (bs->lerp) before = p->adj + bs->adj;
    else if (bs->paired) before = best;
    other_place(cur, best, before, c->reads, other);
    /* By register: one with an element that jumped (a phase that wrapped, a counter, a new object in the slot)
     * takes this frame's value whole; the rest of the set still moves. A change counts as a jump when it is
     * large for the value and, where the step before is known, far larger than the change then: geometry
     * sweeping past the camera changes a lot every step, and is motion. */
    for (e = 0; e < CSET_FLOATS; e += 4) {
        /* xyz and w decide apart: a matrix row is a direction in xyz and a position in w. A wheel spinning 110
         * degrees a step jumps in xyz; taking its w with it put the wheel where the car will be while the body
         * was still on its way, and the wheels bounced against the body every step. */
        int g, jump[2] = { 0, 0 };
        /* A register of whole 64ths in both frames that changed holds a choice, not a place: a particle's cell
         * in its texture atlas (0, 0.125, 0.375...). Blended, the sprite swept across the cells between. */
        int whole = 1, changed = 0;
        /* What the frame before's draw did not look at is some other thing's leavings: the first dent in a car is drawn
         * by a grid of points, and blended from a pedestrian's bones it bent the windows in for an image. */
        if (!c->reads[e / 4] || !bs->reads[e / 4] || (!other[e / 4] && !memcmp(cur + e, best + e, 16))) { memcpy(adj + e, cur + e, 16); snap[e / 4] = 0; continue; }
        for (g = 0; g < 4; g++) {
            float a = cur[e + g] * 64.0f, b = best[e + g] * 64.0f;
            whole &= fabsf(a) <= 4096.0f && fabsf(b) <= 4096.0f && a == floorf(a) && b == floorf(b);
            changed |= cur[e + g] != best[e + g];
        }
        if ((whole && changed) || other[e / 4]) jump[0] = jump[1] = 1;
        /* A long row (a projection's, scaled to the screen: 27000 and more) turning moves an element near zero
         * by more than its own size (-300 to 200) without being anything but a turn; every set shares the
         * camera's, so a fast turn was taken for a cut and the whole pair shown without blending (a full step's
         * judder in crash spins and sharp turns). Its xyz jumps only if the row as a whole moved by half its
         * length. Unit rows (wheels, bones) are judged by element as before. */
        float row_d = 0, row_l = 0;
        for (g = 0; g < 3; g++) {
            float d = cur[e + g] - best[e + g];
            row_d += d * d;
            row_l += cur[e + g] * cur[e + g] > best[e + g] * best[e + g] ? cur[e + g] * cur[e + g] : best[e + g] * best[e + g];
        }
        int long_turn = row_l > 4.0f && row_d <= 0.25f * row_l;
        for (g = 0; g < 4; g++) {
            float v = cur[e + g], d = v - best[e + g], lim = fabsf(v) <= 2.0f ? 0.7f : fabsf(v);
            if (jump[g == 3] || (g < 3 && long_turn)) continue;
            /* Its w is a plane's offset in the row's own units: w / length is a distance in the world. Moving the
             * camera a third of a unit took the projection's w from 16349 to 951, ten times its new size. */
            if (g == 3 && long_turn && (fabsf(d) <= 10.0f * sqrtf(row_l) || view_near(cur, best, e))) continue;
            if (before && fabsf(d) <= 3.0f * fabsf(best[e + g] - before[e + g]) + lim) continue;
            if (!(fabsf(d) <= lim)) jump[g == 3] = 1;
        }
        for (g = 0; g < 4; g++) {
            adj[e + g] = jump[g == 3] ? cur[e + g] : best[e + g];
            differs |= !jump[g == 3] && cur[e + g] != best[e + g];
        }
        snap[e / 4] = (uint8_t)jump[0];
        {   /* A rotation row (unit xyz in both frames) that turned with its position kept: a wheel spinning, not
             * another object. Counted, the four wheels of a car at speed refused its whole set: drawn a step
             * ahead of the frame shown, the wheels bounced. */
            const float *a = best + e, *b = cur + e;
            int spin = jump[0] && !jump[1] &&
                       fabsf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] - 1.0f) < 0.1f &&
                       fabsf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2] - 1.0f) < 0.1f;
            if (!spin) {
                jumps += jump[0] || jump[1];
                if ((jump[0] || jump[1]) && s_reg_jumps[e / 4] && memcmp(s_cut_cur[e / 4], cur + e, 16)) s_reg_jumps[e / 4]--;
                else if (jump[0] || jump[1]) {
                    s_reg_jumps[e / 4]++;
                    memcpy(s_cut_prev[e / 4], best + e, 16); memcpy(s_cut_cur[e / 4], cur + e, 16);
                    s_cut_part[e / 4] = (uint8_t)(jump[0] | jump[1] << 1);
                }
            }
        }
    }
    /* Rotation rows (xyz a unit vector in both frames: a wheel's or bone's matrix) are taken whole from one frame:
     * one that turned more than ~35 degrees snaps (blended, a wheel spinning 110 degrees a step shrank to half
     * its size), and with it the other rows of its matrix, not those of the next one: a car's stands right before
     * its wheels', and took the newer frame's turn at the older one's place. Snapped alone, one row of a wheel's matrix came from
     * the new step and the others from the old: the wheel squashed or vanished at the start of every pair. w
     * (the position) still blends, so the wheels stay with the body. Not counted as jumps. */
    for (k = 0; k < CSET_FLOATS / 4; k++) {
        const float *a = best + 4 * k, *b = cur + 4 * k;
        turn[k] = 0;
        if (!c->reads[k] || !memcmp(a, b, 12)) continue;
        float la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
        turn[k] = (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) && fabsf(la - 1.0f) < 0.1f && fabsf(lb - 1.0f) < 0.1f;
        if (turn[k] && a[0] * b[0] + a[1] * b[1] + a[2] * b[2] < 0.82f) snap[k] = 1;
        snaps |= snap[k] && turn[k];
    }
    for (k = 0; k + 2 < CSET_FLOATS / 4 && snaps; k++) {
        if (!rows_turn(cur + 4 * k)) continue;
        if ((snap[k] && turn[k]) || (snap[k + 1] && turn[k + 1]) || (snap[k + 2] && turn[k + 2]))
            for (e = 0; e < 3; e++) snap[k + e] |= turn[k + e];
        k += 2;     /* three of right angles are one matrix; the next may be aligned with it */
    }
    differs = 0;
    for (e = 0; e < CSET_FLOATS; e++) {
        if (snap[e / 4] && (e % 4 != 3 || (row_small(cur + e - 3) && row_small(best + e - 3)))) adj[e] = cur[e];
        differs |= adj[e] != cur[e];
    }
    if (!differs && !jumps) return;
    ++*moved;
    c->moved = 1;
    /* Many registers jumped: the partner is another object (a pedestrian's bones paired with another's), and
     * blending the rest drew something neither frame has. The set is drawn as this frame has it. A few (a
     * wheel's spin wrapping) are still motion. */
    if (jumps > 4) { ++*refused; return; }
    if (!differs) return;
    c->adj = ci * CSET_FLOATS;
    c->lerp = 1;
}

/* How far apart two constants are, always finite: registers the title leaves at infinity (or NaN) in both
 * frames gave inf - inf = NaN, which no distance is less than, so sets holding one never found a partner and
 * drew where the newer frame has them -- the world stood still between steps and jumped at each new one. */
static float const_distance(float a, float b)
{
    float d;
    if (a == b) return 0.0f;
    d = fabsf(a - b);
    return d <= 1.0e6f ? d : 1.0e6f;   /* NaN and inf too */
}

static uint8_t *s_taken;     /* while set: the frame before's sets already someone's partner, not candidates */

/* The partner among p's sets cand[0..n) for set c; NULL if none. The one at the same place in the draw order
 * (cand[rank]; given only when both frames draw the key as often, nothing culled) unless another's constants are
 * less than half as far: the game draws the same objects in the same order, and nearness alone mistook a car's
 * wheels for each other (one draw each, same mesh: a wheel's spin outweighs a wheelbase), so a tyre was blended
 * toward the next wheel's place, inside the body. Nearness still wins for objects that swapped places in the
 * order (people of one model). */
/* How far apart two sets are in the constants read, or at least `most`. */
static float sets_distance(const float *a, const float *b, const uint8_t *reads, float most)
{
    float d = 0;
    int e;
    for (e = 0; e < CSET_FLOATS && d < most; e += 4)
        if (reads[e / 4] && memcmp(a + e, b + e, 16))
            d += const_distance(a[e], b[e]) + const_distance(a[e + 1], b[e + 1]) +
                 const_distance(a[e + 2], b[e + 2]) + const_distance(a[e + 3], b[e + 3]);
    return d;
}

static const float *nearest_set(const Rec *r, const Rec *p, size_t ci, const uint32_t *cand, size_t n,
                                size_t rank, const CSet **bs)
{
    const float *cur = (const float *)(r->arena + r->sets[ci].cur), *best = NULL;
    const uint8_t *reads = r->sets[ci].reads;
    float beat = 3.0e38f;
    size_t q;
    if (rank < n && !(s_taken && s_taken[cand[rank]])) {
        const float *prev = (const float *)(p->arena + p->sets[cand[rank]].cur);
        best = prev; beat = 0.5f * sets_distance(cur, prev, reads, 3.0e38f); *bs = &p->sets[cand[rank]];
    }
    for (q = 0; q < n; q++) {
        const float *prev = (const float *)(p->arena + p->sets[cand[q]].cur);
        float d;
        if (q == rank || (s_taken && s_taken[cand[q]])) continue;
        d = sets_distance(cur, prev, reads, beat);
        if (d < beat) { beat = d; best = prev; *bs = &p->sets[cand[q]]; }
    }
    return best;
}

/* What each register value of this frame was a frame earlier, by majority over the paired sets. The camera's rows,
 * or a car's, are the same value in every set that uses them, so they moved the same way in all of them: a set
 * whose own pairing failed or guessed wrong takes them from the others. One set draws many things (every tree, a
 * street of fronts); left as the new frame has it, they all stood a step ahead of the road. */
typedef struct { float cur[4], prev[2][4]; int32_t lead[2]; } RowWas;     /* [1]: by sets not blended themselves */
#define ROWS 16384
static uint32_t s_rows_used[ROWS], s_rows_n;    /* the entries taken: clearing the whole table took a megabyte a frame */
static RowWas *row_find(RowWas *rows, const float *cur, int add)
{
    uint32_t h = (uint32_t)(fnv32x4(cur) >> 48) & (ROWS - 1), n;
    for (n = 0; n < 32; n++, h = (h + 1) & (ROWS - 1)) {
        int used = rows[h].lead[0] || rows[h].lead[1];
        if (!used && !add) return NULL;
        if (!used) {
            memcpy(rows[h].cur, cur, 16);
            if (s_rows_n < ROWS) s_rows_used[s_rows_n++] = h;
            return &rows[h];
        }
        if (!memcmp(rows[h].cur, cur, 16)) return &rows[h];
    }
    return NULL;
}

#define PAIR_WINDOW 24
#define BODY_WINDOW 96          /* a car's windows are drawn after all its other parts, and those of the cars around */
/* row_find, looking first at the one found last for this register: most sets hold the same as the set before. */
static RowWas *row_near(RowWas *rows, RowWas **near_, const float *cur, int add)
{
    if (!*near_ || memcmp((*near_)->cur, cur, 16)) *near_ = row_find(rows, cur, add);
    return *near_;
}

/* A refused set's part with a place of its own (a car's wing, a mudflap, a wheel) has nobody to agree with. Drawn
 * near a set whose move is known, close to it, and moved as far, it is part of the same thing. Turned as that is
 * in both frames it is taken whole; else (a wheel) it keeps this frame's turn. */
static void rows_follow(Rec *r, const Rec *p, RowWas *rows)
{
    size_t n, m;
    int e, k;
    /* A car in a crash: its dents and textures changed all at once, and with every part of it refused none knew how it
     * moved. The same shape within a length and a half of its partner and turned as it was is that part. */
    for (n = 0; n < r->nsets; n++) {
        const CSet *c = &r->sets[n], *was = c->paired ? &p->sets[c->partner] : NULL;
        if (!was || !c->refused || (c->key[0] != was->key[0] && c->key[2] != was->key[2])) continue;
        for (e = 0; e + 12 <= CSET_FLOATS; e += 4) {
            const float *a = (const float *)(r->arena + c->cur) + e, *b = (const float *)(p->arena + was->cur) + e;
            float *adj = r->adj + n * CSET_FLOATS + e;
            int same = 1;
            if (!c->reads[e / 4] || !rows_turn(a) || !rows_turn(b) || row_small(a) || row_small(b)) continue;
            for (k = 0; k < 12; k += 4)
                same &= fabsf(a[k + 3] - b[k + 3]) < 1.5f && a[k] * b[k] + a[k + 1] * b[k + 1] + a[k + 2] * b[k + 2] > 0.99f;
            for (k = 0; k < 12 && same; k += 4) if (!memcmp(adj + k, a + k, 16)) memcpy(adj + k, b + k, 16);
            e += 8;
        }
    }
    for (n = 0; n < r->nsets; n++) {
        const CSet *c = &r->sets[n];
        const float *cur = (const float *)(r->arena + c->cur), *raw;
        float *adj = r->adj + n * CSET_FLOATS;
        if (!c->paired || !c->refused) continue;
        raw = (const float *)(p->arena + p->sets[c->partner].cur);
        for (e = 0; e < CSET_FLOATS; e += 4) {
            float d = cur[e + 3] - raw[e + 3];
            int with = 0;       /* 1: goes with another; 2: and turned as it did */
            const float *body = NULL, *body_was = NULL;     /* a refused one beside it, whose move is known */
            if (!c->reads[e / 4]) continue;
            if (memcmp(adj + e, cur + e, 16) || !memcmp(raw + e, cur + e, 16) || !row_unit(cur + e) || !row_unit(raw + e) ||
                (row_small(cur + e) && row_small(raw + e)))     /* a person's arm bent the wrong way */
                continue;
            for (m = n > BODY_WINDOW ? n - BODY_WINDOW : 0; m < r->nsets && m <= n + BODY_WINDOW && with < 2; m++) {
                const float *b = (const float *)(r->arena + r->sets[m].cur) + e, *was = r->adj + m * CSET_FLOATS + e;
                if (!r->sets[m].reads[e / 4] || !row_unit(b) || !memcmp(b, was, 16)) continue;
                if (!(fabsf(b[3] - cur[e + 3]) < 3.0f)) continue;
                if (!body && r->sets[m].refused && m + PAIR_WINDOW >= n && m <= n + PAIR_WINDOW) { body = b; body_was = was; }
                if (!(fabsf(b[3] - was[3] - d) < 0.3f)) continue;
                if (!memcmp(b, cur + e, 12) && !memcmp(was, raw + e, 12)) with = 2;
                else if (m + PAIR_WINDOW >= n && m <= n + PAIR_WINDOW) with = 1;
            }
            if (with) {
                RowWas *w = row_find(rows, cur + e, 1);
                if (with == 2) memcpy(adj + e, raw + e, 12);
                adj[e + 3] = raw[e + 3];
                if (w && !w->lead[0]) { memcpy(w->prev[0], adj + e, 16); w->lead[0] = 1; }
            }
            /* A wheel of that car, taken for the one across from it: as far as the body went. */
            else if (body && c->key[0] != p->sets[c->partner].key[0]) adj[e + 3] -= body[3] - body_was[3];
        }
    }
}

static void rows_agree(Rec *r, const Rec *p)
{
    static RowWas *rows;
    static const float zero[4];
    RowWas *near_[CSET_FLOATS / 4] = { 0 };
    size_t n;
    int e, pass;
    if (!rows && !(rows = (RowWas *)calloc(ROWS, sizeof *rows))) return;
    while (s_rows_n) memset(&rows[s_rows_used[--s_rows_n]], 0, sizeof *rows);
    for (n = 0; n < r->nsets; n++) {
        const CSet *c = &r->sets[n];
        const float *cur = (const float *)(r->arena + c->cur);
        const float *was, *raw;
        /* A set refused for what else jumped in it (a car's holds its wheels, and leftovers of other things) may
         * still have its own rows right. One alone may be another object; where three agree it is the same one. */
        int weak = !c->lerp && c->moved;
        if (!c->paired) continue;
        was = c->moved ? r->adj + n * CSET_FLOATS : cur;
        raw = (const float *)(p->arena + p->sets[c->partner].cur);
        for (e = 0; e < CSET_FLOATS; e += 4) {
            RowWas *w;
            if (!c->reads[e / 4]) continue;
            /* A row that jumped (taken as it is now, though its partner's differs) does not say it stood still. */
            if (!memcmp(cur + e, was + e, 16) && memcmp(cur + e, raw + e, 16)) continue;
            if (!memcmp(cur + e, zero, 16) || !(w = row_near(rows, &near_[e / 4], cur + e, 1))) continue;
            if (!w->lead[weak]) { memcpy(w->prev[weak], was + e, 16); w->lead[weak] = 1; }
            else if (!memcmp(w->prev[weak], was + e, 16)) w->lead[weak]++;
            else if (--w->lead[weak] == 0) { memcpy(w->prev[weak], was + e, 16); w->lead[weak] = 1; }
        }
    }
    for (n = 0; n < r->nsets; n++) r->sets[n].refused = r->sets[n].moved && !r->sets[n].lerp;
    for (pass = 0; pass < 2; pass++) {      /* again: the first says how the bodies of rows_follow's parts moved */
        if (pass) rows_follow(r, p, rows);
        for (n = 0; n < r->nsets; n++) {
            CSet *c = &r->sets[n];
            const float *cur = (const float *)(r->arena + c->cur);
            float *adj = r->adj + n * CSET_FLOATS;
            int own = c->lerp && c->paired;
            if (!c->lerp) memcpy(adj, cur, CSET_FLOATS * sizeof *adj);
            c->lerp = 0;
            /* One whose places moved as the others say is itself: its colours and light are its own. A car driving
             * into the shade another stood in took from it that nothing had changed, or the sun the other left. */
            for (e = 0; e < CSET_FLOATS && own; e += 4) {
                const RowWas *w = c->reads[e / 4] && !row_small(cur + e) ? row_near(rows, &near_[e / 4], cur + e, 0) : NULL;
                own = !w || w->lead[0] < 2 || !memcmp(adj + e, w->prev[0], 16);
            }
            for (e = 0; e < CSET_FLOATS; e += 4) {
                const RowWas *w = c->reads[e / 4] && memcmp(cur + e, zero, 16) && !(own && row_small(cur + e))
                    ? row_near(rows, &near_[e / 4], cur + e, 0) : NULL;
                if (w && w->lead[0] && (w->lead[0] > 1 || !c->paired || !memcmp(adj + e, cur + e, 16)))
                    memcpy(adj + e, w->prev[0], 16);
                else if (w && !w->lead[0] && w->lead[1] >= 3) memcpy(adj + e, w->prev[1], 16);
                c->lerp |= memcmp(adj + e, cur + e, 16) != 0;
            }
            c->adj = n * CSET_FLOATS;
        }
    }
}

/* A camera that turns as it moves: its rows hold the turn times the place in w, and half way between two of those is
 * not half way along. The player's car, blended for itself, swung half a pixel to the side in every other image of a
 * bend. bend is what each row's w lacks of the straight way, times t (1 - t). */
static void camera_bend(const Rec *r, CSet *c)
{
    const float *cur = (const float *)(r->arena + c->cur) + 4 * FLARE_CAMERA, *was = r->adj + c->adj + 4 * FLARE_CAMERA;
    float a[3], b[3];
    int k;
    memset(c->bend, 0, sizeof c->bend);
    if (!c->lerp || !rows_centre(cur, cur + 4, cur + 12, a) || !rows_centre(was, was + 4, was + 12, b)) return;
    for (k = 0; k < CAMERA_ROWS; k++) {
        const float *x = cur + 4 * k, *y = was + 4 * k;
        double ax = (double)x[0] * a[0] + (double)x[1] * a[1] + (double)x[2] * a[2] + x[3];
        double by = (double)y[0] * b[0] + (double)y[1] * b[1] + (double)y[2] * b[2] + y[3];
        /* as far from the camera in both: a plane that goes with it */
        if (!(fabs(ax - by) <= 0.02 * sqrt((double)x[0] * x[0] + (double)x[1] * x[1] + (double)x[2] * x[2]))) continue;
        c->bend[k] = (x[0] - y[0]) * (a[0] - b[0]) + (x[1] - y[1]) * (a[1] - b[1]) + (x[2] - y[2]) * (a[2] - b[2]);
    }
}

/* Pair this frame's constant sets with the frame before's: same key, the nearest constants among those near
 * the same place in the frame. Sets left over (the draw's index count changed: geometry culled differently)
 * are paired the same way on the key without the count, then on the one without the textures, but only with sets of the frame before left over too:
 * taking one already paired gave a car's changed part another part's place, and the car flashed a black slab
 * across itself at the start of a pair. */
static void rec_pair(Rec *r, const Rec *p)
{
    static uint32_t *co, *po;
    static size_t co_cap, po_cap, taken_cap;
    static uint8_t *taken;
    size_t cn = 0, pn = 0, ci, pi, n, moved = 0, refused = 0;
    int pass;
    void *g;
    uint8_t camera[CSET_FLOATS / 4];
    r->stat_lerp = r->stat_paired = 0;
    r->cut = 0;
    memset(s_reg_jumps, 0, sizeof s_reg_jumps);
    if (!p || !r->nsets || !p->nsets) return;
    if (!(g = rec_grow(r->adj, &r->adj_cap, r->nsets * CSET_FLOATS, sizeof *r->adj))) return;
    r->adj = (float *)g;
    for (pass = 0; pass < 3; pass++) {
        if (!set_order(r, pass, &co, &co_cap, &cn) || !set_order(p, pass, &po, &po_cap, &pn)) { s_taken = NULL; return; }
        if (pass) {                 /* by the loose key; the frame before's partners are taken */
            if (!(g = rec_grow(taken, &taken_cap, p->nsets, 1))) return;
            s_taken = taken = (uint8_t *)g;
            memset(s_taken, 0, p->nsets);
            for (n = 0; n < r->nsets; n++)
                if (r->sets[n].paired) s_taken[r->sets[n].partner] = 1;
            /* The registers most pairs so far changed in: the camera's, shared by everything drawn. */
            {
                uint32_t cnt[CSET_FLOATS / 4] = { 0 }, paired = 0;
                int e;
                for (n = 0; n < r->nsets; n++) {
                    const float *a, *b;
                    if (!r->sets[n].paired) continue;
                    a = (const float *)(r->arena + r->sets[n].cur);
                    b = (const float *)(p->arena + p->sets[r->sets[n].partner].cur);
                    paired++;
                    for (e = 0; e < CSET_FLOATS; e += 4)
                        cnt[e / 4] += r->sets[n].reads[e / 4] && memcmp(a + e, b + e, 16) != 0;
                }
                for (e = 0; e < CSET_FLOATS / 4; e++) camera[e] = cnt[e] * 2 > paired;
            }
        }
        ci = pi = 0;
        while (ci < cn && pi < pn) {
#define SKEY(R, i) ((R)->sets[i].key[pass])
            uint64_t key = SKEY(r, co[ci]);
            size_t c0 = ci, p0, p1, j, k = 0;
            while (pi < pn && SKEY(p, po[pi]) < key) pi++;
            p0 = pi;
            while (pi < pn && SKEY(p, po[pi]) == key) pi++;
            p1 = pi;
            while (ci < cn && SKEY(r, co[ci]) == key) ci++;
#undef SKEY
            if (p0 == p1) continue;
            for (j = c0; j < ci; j++) {
                const CSet *bs = NULL;
                const float *best;
                size_t at, count = p1 - p0, lo, hi;
                if (r->sets[co[j]].paired) continue;
                /* Near the same place among the unpaired ones: count them as they come. */
                at = pass ? k++ : j - c0;
                if (at >= count) at = count - 1;
                lo = at > PAIR_WINDOW ? at - PAIR_WINDOW : 0;
                hi = at + PAIR_WINDOW + 1 < count ? at + PAIR_WINDOW + 1 : count;
                if ((best = nearest_set(r, p, co[j], po + p0 + lo, hi - lo, !pass && count == ci - c0 ? at - lo : (size_t)-1, &bs)) != NULL)
                {
                    pair_set(r, p, co[j], best, bs, &moved, &refused);
                    if (s_taken) s_taken[bs - p->sets] = 1;
                    /* Paired across a change of geometry, it is blended only if nothing but the camera moved
                     * (a building culled differently). Else a black car-shaped slab rose over the player's car
                     * for a few frames (likely its shadow: blending two flattenings onto different ground is
                     * not flat). */
                    if (pass && r->sets[co[j]].lerp) {
                        /* ... or the rest moved on as it moved the step before: the player's car changes its index
                         * count from step to step, and held to the camera rule its moving parts were drawn a step
                         * ahead (the wheels bounced against the body). Allowing a change of a fifth of the value
                         * instead paired one part of the car with another (positions are in the thousands): the
                         * car's front was drawn over its back for a frame. Motion repeats from step to step; the
                         * distance between two parts does not. Wheel spins are already taken whole (from == a). */
                        const float *a = (const float *)(r->arena + r->sets[co[j]].cur);
                        const float *from = r->adj + r->sets[co[j]].adj, *pb = NULL;
                        int e;
                        if (bs->lerp) pb = p->adj + bs->adj;
                        else if (bs->paired) pb = best;
                        for (e = 0; e < CSET_FLOATS; e++) {
                            float v = pb && from[e] == best[e] ? best[e] - pb[e] : 0.0f, d = a[e] - from[e];
                            if (!camera[e / 4] && d != 0.0f && !(fabsf(d - v) <= 0.05f + 0.1f * fabsf(v))) {
                                r->sets[co[j]].lerp = 0;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }
    s_taken = NULL;
    /* A register all that moved shares (the camera's) jumped: a cut, not motion (over half can share the leftovers
     * of one large array: three quarters). Show
     * the frame as drawn. A crash camera cutting to a new angle jumped only the camera's four registers in every
     * set, under the count above, and the frame in between showed the road from behind the camera: black. */
    {
        int cut = 0;
        for (n = 0; n < CSET_FLOATS / 4 && !cut && moved >= 8; n++) cut = s_reg_jumps[n] * 4 > (int32_t)moved * 3;
        if (cut)
            for (n = 0; n < r->nsets; n++) r->sets[n].lerp = 0;
        r->cut = cut;
        if (!cut) rows_agree(r, p);
        if (cut && getenv("RECOMP_INTERP_TRACE") && atoi(getenv("RECOMP_INTERP_TRACE")) >= 3) {
            size_t worst = 0;
            for (n = 1; n < CSET_FLOATS / 4; n++) if (s_reg_jumps[n] > s_reg_jumps[worst]) worst = n;
            fprintf(stderr, "[CUT] moved %zu refused %zu reg %zu jumped in %d part %d prev %g %g %g %g cur %g %g %g %g\n",
                    moved, refused, worst, s_reg_jumps[worst], s_cut_part[worst],
                    s_cut_prev[worst][0], s_cut_prev[worst][1], s_cut_prev[worst][2], s_cut_prev[worst][3],
                    s_cut_cur[worst][0], s_cut_cur[worst][1], s_cut_cur[worst][2], s_cut_cur[worst][3]);
        }
    }
    for (n = 0; n < r->nsets; n++) {
        r->stat_lerp += r->sets[n].lerp;
        camera_bend(r, &r->sets[n]);
    }
}

/* The pixel constants that are amounts: the combiners' colours, the fog's, how far a bump shifts. */
static void shade_blend(PSConsts *a, const PSConsts *was, float t)
{
#define MIX(f) do { float *x = (float *)a->f; const float *y = (const float *)was->f; size_t k; \
        for (k = 0; k < sizeof a->f / 4; k++) x[k] = y[k] + (x[k] - y[k]) * t; } while (0)
    MIX(cf0); MIX(cf1); MIX(fin_c0); MIX(fin_c1); MIX(fog_color); MIX(bump_mat); MIX(bump_lum);
#undef MIX
}

/* Whether what the set draws has a place of its own and left it (its matrix, not the camera's, moved). */
static int set_travels(const Rec *r, const CSet *c)
{
    const float *cur = (const float *)(r->arena + c->cur), *was = r->adj + c->adj;
    int k;
    for (k = 0; k < CSET_FLOATS / 4; k++)
        if (c->reads[k] && (k < FLARE_CAMERA || k >= FLARE_CAMERA + CAMERA_ROWS) && row_unit(cur + 4 * k) &&
            !row_small(cur + 4 * k) && memcmp(cur + 4 * k, was + 4 * k, 16)) return 1;
    return 0;
}

/* A car's paint has the sun on it from its pixel constants. Left as the new frame has them, a car driving into the
 * shade was lit by neither frame's light for an image. */
static void shades_was(Rec *r, const Rec *p)
{
    size_t n, k, q;
    r->nshades = 0;
    if (!p || r->cut) return;
    for (n = 0; n < r->nsets; n++) {        /* not what stands: a stretch of road was paired with the next, in other light */
        const CSet *c = &r->sets[n], *b;
        if (!c->paired || !c->lerp || c->ndraw != (b = &p->sets[c->partner])->ndraw || !set_travels(r, c)) continue;
        for (k = 0; k < c->ndraw; k++) {
            const SetDraw *d = &r->draws[c->draw0 + k];
            const PSConsts *now = (const PSConsts *)(r->arena + d->ps);
            const PSConsts *was = (const PSConsts *)(p->arena + p->draws[b->draw0 + k].ps);
            PSConsts back = *now;
            void *g;
            if (memcmp(now, was, offsetof(PSConsts, cf0)) || now->fin0 != was->fin0 || now->fin1 != was->fin1 ||
                now->stage_prog != was->stage_prog) continue;           /* another material */
            shade_blend(&back, was, 0.0f);
            if (!memcmp(&back, now, sizeof back)) continue;
            /* The same there already in the same colours: a stretch of road, paired with the next one, in the shade. */
            for (q = 0; q < p->nsets && !(p->sets[q].key[1] == c->key[1] && k < p->sets[q].ndraw &&
                 !memcmp(p->arena + p->draws[p->sets[q].draw0 + k].ps, now, sizeof *now)); q++) ;
            if (q < p->nsets) continue;
            if (!(g = rec_grow(r->shades, &r->shades_cap, r->nshades + 1, sizeof *r->shades))) return;
            r->shades = (Shade *)g;
            r->shades[r->nshades].op = d->op;
            r->shades[r->nshades].ps = d->ps;
            r->shades[r->nshades++].was = *was;
        }
    }
}

/* When the title's current simulation step was scheduled to begin and how long a step is
 * (nv2a_sdlgpu_tick_started; 0 if the title never says). Frames are placed in time by it: a flip comes
 * when the title finishes drawing, which varies with the work in it. Seconds on the performance counter. */
static int64_t s_tick_qpc, s_step_qpc;
/* The spacing of frames in between, in eighths of what one costs (interp_interval): 12 to 64. */
static int s_interp_room = 12;
static SDL_SpinLock s_tick_lock;

void nv2a_sdlgpu_tick_started(double start, double step)
{
    double f = (double)qpf();
    int64_t now = qpc(), st = (int64_t)(start * f), sp = (int64_t)(step * f);
    SDL_LockSpinlock(&s_tick_lock);
    s_tick_qpc = st;
    s_step_qpc = sp;
    s_late_avg += ((now - st < sp ? now - st : sp) - s_late_avg) / 8;
    SDL_UnlockSpinlock(&s_tick_lock);
    /* Frames in between take GPU time from the title's own. A step that begins more than a step after it was
     * due is late; the title's clock catches up for at most 133 ms and then drops the time (at 4x scale and
     * MSAA a race made 20-25 steps a second, not 30, and a car took 0.6 s longer to reach 20 m/s). Late for
     * more than 267 ms running counts: catching up after a hitch (a race starting) is late for at most 133.
     * While steps are late, frames in between are spaced further apart at once; while not, closer again,
     * slowly. Measured here, at every step: the flips the renderer keeps miss some, and by the gaps between
     * flips or the step clock's own periods a title that has fallen behind looks on time. */
    if (SDL_GetAtomicInt(&s_interp_on) && sp > 0) {
        static int streak, calm, was, hold = 12, began;
        static int64_t ended, eased;
        int late;
        streak = now - st > sp ? streak + 1 : 0;
        late = streak * sp > qpf() * 4 / 15;
        /* Late again within half a minute: they were too close where they had come back to, and stay further apart than
         * that (`hold`) for a while. Coming all the way back, settings a little too heavy ran the title late anew
         * every second or two. */
        if (late && !was && ended && now - ended < 30 * qpf()) {
            hold = s_interp_room + 8 > hold + 8 ? s_interp_room + 8 : hold + 8;
            if (hold > 64) hold = 64;
        }
        was = late;
        if (late) ended = eased = now;
        else if (hold > 12 && now - eased > 2 * qpf()) { hold--; eased = now; }
        if (late) s_interp_room = s_interp_room + 4 > 64 ? 64 : s_interp_room + 4;
        else s_interp_room -= s_interp_room > hold;
        /* Keeping frames costs too (every target the frame draws copied at each flip: 1.8 GB of them at 4x
         * scale). If steps are still late with frames in between as far apart as they go, the title gets the
         * GPU to itself for a while (frames repeat, as with the mod off), then interpolation tries again. */
        s_win_late += late;
        if (++s_win_flips >= qpf() / sp) {        /* a second of steps */
            if (getenv("RECOMP_INTERP_TRACE"))
                fprintf(stderr, "[INTERP] window: %d of %d steps late, room %d, flip %.2f ms after its step began, "
                        "frame %.2f ms\n", s_win_late, s_win_flips, s_interp_room,
                        (double)s_flip_avg * 1000.0 / (double)qpf(), (double)s_interp_cost * 1000.0 / (double)qpf());
            /* The whole second about that far apart, not one spent getting there. */
            if (began > 48 && s_interp_room >= 64 && s_win_late * 2 > s_win_flips && now >= s_interp_off_until) {
                s_interp_off_until = now + s_interp_backoff * qpf();
                fprintf(stderr, "[INTERP] %d of %d steps late: paused for %d s (graphics settings too heavy for "
                        "frames in between)\n", s_win_late, s_win_flips, s_interp_backoff);
                if (s_interp_backoff < 20) s_interp_backoff *= 2;
                s_interp_room = hold > 32 ? hold : 32;
                calm = 0;
            }
            /* Ten seconds without trouble: it was something else on the computer. The next pause is short again. */
            if (s_win_late || now < s_interp_off_until) calm = 0;
            else if (++calm >= 10) s_interp_backoff = 5;
            s_win_late = s_win_flips = 0;
            began = s_interp_room;
        }
    }
}

/* The byte offsets of a draw's blendable attribute elements in its vertex bytes (a buffer reused by each call):
 * floats, and shorts (offset | ELEM_S16; HUD sprites and compressed meshes carry their positions as shorts). */
#define ELEM_S16 0x80000000u
static float elem_get(const uint8_t *b, uint32_t off)
{
    return off & ELEM_S16 ? (float)*(const int16_t *)(b + (off & ~ELEM_S16)) : *(const float *)(b + off);
}

static void elem_set(uint8_t *b, uint32_t off, float x)
{
    if (!(off & ELEM_S16)) { *(float *)(b + off) = x; return; }
    x = floorf(x + 0.5f);
    *(int16_t *)(b + (off & ~ELEM_S16)) = (int16_t)(x < -32768.0f ? -32768.0f : x > 32767.0f ? 32767.0f : x);
}

static uint32_t float_offsets(const Rec *r, const VDraw *v, const uint32_t **out)
{
    static _Thread_local uint32_t *buf;
    static _Thread_local size_t cap;
    const UbConsts *u = (const UbConsts *)(r->arena + v->ubc);
    uint32_t k, n, c, count = 0;
    for (k = 0; k < 16; k++) {
        uint32_t rel = u->at[k][0] - v->gpu, st = u->at[k][1], sz = u->at[k][3], fmt = u->at[k][2];
        uint32_t eb = fmt == 2u ? 4 : 2, tag = fmt == 2u ? 0 : ELEM_S16;
        if (!sz || (fmt != 2u && fmt != 1u && fmt != 5u) || sz > 4) continue;
        for (n = 0; rel + n * st + eb * sz <= v->len; n++) {
            void *g = rec_grow(buf, &cap, count + sz, sizeof *buf);
            if (!g) { *out = buf; return count; }
            buf = (uint32_t *)g;
            for (c = 0; c < sz; c++) buf[count++] = (rel + n * st + eb * c) | tag;
            if (!st) break;
        }
    }
    *out = buf;
    return count;
}

static int float_jumps(float a, float b)
{
    return !(fabsf(b - a) <= (fabsf(b) <= 2.0f ? 0.7f : fabsf(b)));
}

static uint32_t *vd_order(const Rec *r, uint32_t **keep, size_t *cap)
{
    size_t i;
    void *g = rec_grow(*keep, cap, r->nvd + 1, sizeof **keep);
    if (!g) return NULL;
    *keep = (uint32_t *)g;
    for (i = 0; i < r->nvd; i++) (*keep)[i] = (uint32_t)i;
    return !r->nvd || sort_by_key(*keep, r->nvd, &r->vd[0].key, sizeof *r->vd) ? *keep : NULL;
}

/* Draws whose vertex bytes change between frames (geometry the title rebuilds each step, such as building
 * fronts) have their motion there, not in the constants. Each is paired with the same draw a frame earlier
 * (the same key, the nearest vertices close by in the frame), and that frame's bytes are kept beside its own
 * so a replay can blend their float attributes. A draw whose floats mostly jump is left as drawn. */
#define VPAIR_WINDOW 8
/* Diagnostic (RECOMP_INTERP_SELFCHECK): draws with changed vertices this frame by fate: no partner, unchanged,
 * floats jumped, other bytes changed, positions incoherent. */
static uint32_t s_vwhy[5];
/* The attribute with a draw's positions: the first, or the second behind a packed normal. */
static const uint32_t *vd_position(const UbConsts *u)
{
    return u->at[0][2] == 6u && u->at[0][3] == 1u && u->at[1][2] == 2u && u->at[1][3] == 3u ? u->at[1] : u->at[0];
}

/* Whether a draw's points moved as one solid thing (turned, carried): each as far as before from the first and from
 * the middle one. A knocked-over lamp post is, whose points and normals the title works out anew each step. */
static int moved_solid(const Rec *r, const VDraw *v, const uint8_t *pb, const uint8_t *cb)
{
    const uint32_t *pos = vd_position((const UbConsts *)(r->arena + v->ubc));
    uint32_t rel = pos[0] - v->gpu, st = pos[1], n, k, c, count;
    float size = 0, off = 0;
    if (pos[2] != 2u || pos[3] < 3u || st < 12 || rel >= v->len) return 0;
    count = (v->len - rel + st - 12) / st;
    if (count < 8) return 0;        /* a few points, such as one sprite's, prove nothing */
    for (k = 0; k < 2; k++)
        for (n = 0; n < count; n++) {
            float a = 0, b = 0, d;
            for (c = 0; c < 3; c++) {
                uint32_t at = rel + n * st + 4 * c, from = rel + (k ? count / 2 : 0) * st + 4 * c;
                float x = elem_get(pb, at) - elem_get(pb, from), y = elem_get(cb, at) - elem_get(cb, from);
                a += x * x; b += y * y;
            }
            a = sqrtf(a); b = sqrtf(b); d = fabsf(a - b);
            if (!(d <= off)) off = d == d ? d : 3e38f;
            if (b > size) size = b;
        }
    return size > 0 && off <= 0.01f * size;
}

/* The bytes of a draw of packed 2D points that show: such a list (a race's name tags) ends in stray points, all at one
 * place that is anew any place each step. Judged with them, no tag was ever the same tag moved. */
static uint32_t shown_len(const UbConsts *u, const VDraw *v, const uint8_t *b)
{
    uint32_t st = u->at[0][1], n;
    if (u->at[0][0] != v->gpu || (u->at[0][2] != 1u && u->at[0][2] != 5u) || u->at[0][3] != 2u || !st) return v->len;
    n = v->len / st;
    if (n < 5) return v->len;
    for (n--; n > 4 && !memcmp(b + n * st, b + (n - 1) * st, 4); n--) ;
    return n * st;
}

/* A flat quad whose picture moved by half its own size or more shows another one: a speed's digit, read half way
 * between two of them in the font's sheet, was the end of the one and the start of the other. A map scrolls by less.
 * Such a quad's place blends, and its picture (in `was`, the frame before's bytes) is this frame's. */
static void other_pictures(const UbConsts *u, const VDraw *v, uint8_t *was, const uint8_t *now, uint32_t shown)
{
    uint32_t k, n, i, c, st = u->at[0][1];
    if (u->at[0][0] != v->gpu || (u->at[0][2] != 1u && u->at[0][2] != 5u) || u->at[0][3] != 2u || !st) return;
    for (k = 1; k < 16; k++) {
        uint32_t rel = u->at[k][0] - v->gpu;
        if ((u->at[k][2] != 1u && u->at[k][2] != 5u) || u->at[k][3] < 2 || u->at[k][1] != st || rel + 4 > st) continue;
        for (n = 0; (n + 4) * st <= shown; n += 4) {
            int other = 0;
            for (c = 0; c < 2; c++) {
                float lo = 3e38f, hi = -3e38f, move = 0;
                for (i = 0; i < 4; i++) {
                    uint32_t at = ((n + i) * st + rel + 2 * c) | ELEM_S16;
                    float x = elem_get(now, at), d = fabsf(x - elem_get(was, at));
                    if (x < lo) lo = x;
                    if (x > hi) hi = x;
                    if (d > move) move = d;
                }
                other |= move > 0.5f * (hi - lo);
            }
            for (i = 0; i < 4 && other; i++) memcpy(was + (n + i) * st + rel, now + (n + i) * st + rel, 4);
        }
    }
}

static void rec_vpair(Rec *r, const Rec *p)
{
    static uint32_t *co, *po;
    static size_t co_cap, po_cap, still_cap;
    static uint8_t *still;
    size_t ci = 0, pi = 0;
    void *grown;
    r->stat_vblend = 0;
    memset(s_vwhy, 0, sizeof s_vwhy);
    /* Across a cut (rec_pair) vertices do not blend either: geometry rebuilt in screen space for the new view
     * (sprites, glare) would be drawn part way from where the old camera saw it. */
    if (!p || r->cut || !r->nvd || !p->nvd || !vd_order(r, &co, &co_cap) || !vd_order(p, &po, &po_cap)) return;
    while (ci < r->nvd && pi < p->nvd) {
        uint64_t key = r->vd[co[ci]].key;
        size_t c0 = ci, p0, p1, j;
        while (pi < p->nvd && p->vd[po[pi]].key < key) pi++;
        p0 = pi;
        while (pi < p->nvd && p->vd[po[pi]].key == key) pi++;
        p1 = pi;
        while (ci < r->nvd && r->vd[co[ci]].key == key) ci++;
        if (p0 == p1) { s_vwhy[0] += (uint32_t)(ci - c0); continue; }
        /* What is drawn again just as it was is itself, not where something else was: a piece of ground or wall
         * come into view was paired with one beside it, still there, and slid in from its place over the road. */
        if (!(grown = rec_grow(still, &still_cap, p1 - p0, 1))) return;
        still = (uint8_t *)grown;
        memset(still, 0, p1 - p0);
        for (j = c0; j < ci; j++) {
            size_t q;
            r->vd[co[j]].same = 0;
            for (q = p0; q < p1; q++)
                if (p->vd[po[q]].hash == r->vd[co[j]].hash) still[q - p0] = r->vd[co[j]].same = 1;
        }
        for (j = c0; j < ci; j++) {
            VDraw *v = &r->vd[co[j]];
            const VDraw *best = NULL;
            const float *cur = (const float *)(r->vmem + v->cur);
            if (v->pin) continue;
            if (v->same || v->still) { s_vwhy[1]++; continue; }          /* unchanged: nothing to blend */
            size_t at = j - c0, count = p1 - p0, lo, hi, q;
            float best_d = 3.0e38f;
            const UbConsts *u = (const UbConsts *)(r->arena + v->ubc);
            int solid, packed = u->at[0][2] == 1u || u->at[0][2] == 5u;
            uint32_t shown = shown_len(u, v, r->vmem + v->cur), words = shown / (packed ? 2 : 4), e;
            uint32_t floats = 0, jumps = 0;
            void *g;
            if (words > 64) words = 64;
            if (at >= count) at = count - 1;
            lo = at > VPAIR_WINDOW ? at - VPAIR_WINDOW : 0;
            hi = at + VPAIR_WINDOW + 1 < count ? at + VPAIR_WINDOW + 1 : count;
            for (q = lo; q < hi; q++) {
                const VDraw *c = &p->vd[po[p0 + q]];
                const float *prev = (const float *)(p->vmem + c->cur);
                float d = 0;
                if (still[q]) continue;
                for (e = 0; e < words && d < best_d; e++) {
                    float x = packed ? fabsf((float)((const int16_t *)cur)[e] - (float)((const int16_t *)prev)[e])
                                     : fabsf(cur[e] - prev[e]);
                    d += x == x ? x : 1.0e6f;
                }
                if (d < best_d) { best_d = d; best = c; }
            }
            if (!best) { s_vwhy[0]++; continue; }
            {
                const uint8_t *pb = p->vmem + best->cur, *cb = r->vmem + v->cur;
                const uint32_t *offs;
                uint32_t f;
                floats = float_offsets(r, v, &offs);
                for (f = 0; f < floats; f++) if ((offs[f] & ~ELEM_S16) < shown)
                    jumps += (uint32_t)float_jumps(elem_get(pb, offs[f]), elem_get(cb, offs[f]));
            }
            solid = moved_solid(r, v, p->vmem + best->cur, r->vmem + v->cur);
            if (!floats || (!solid && jumps * 8 > floats)) { s_vwhy[2]++; continue; }
            if (!solid) {   /* Its other bytes (packed colours, normals) changed too: not the same geometry moved but new
                 * content in the same places, such as a particle system's sprites (fading, respawned). Blended,
                 * a bright patch flashed beside a car pushing against a truck at the start of every pair. */
                static uint8_t *cover;
                static size_t cover_cap;
                const uint8_t *pb = p->vmem + best->cur, *cb = r->vmem + v->cur;
                const uint32_t *offs;
                uint32_t f, nf = float_offsets(r, v, &offs), b, same = 1;
                void *gc = rec_grow(cover, &cover_cap, v->len, 1);
                if (!gc) continue;
                cover = (uint8_t *)gc;
                memset(cover, 0, v->len);
                for (f = 0; f < nf; f++) memset(cover + (offs[f] & ~ELEM_S16), 1, offs[f] & ELEM_S16 ? 2 : 4);
                for (b = 0; b < shown && same; b++) same = cover[b] || pb[b] == cb[b];
                if (!same) { s_vwhy[3]++; continue; }
            }
            {   /* Its positions did not move together: each vertex's move must be within a tenth of the draw's
                 * size of the first's (a rigid move, a turn, a dent). Else it is other geometry in the same
                 * places, paired by mistake (a car's body pieces in a crash), and blended it tore. */
                const uint32_t *pos = vd_position((const UbConsts *)(r->arena + v->ubc));
                const uint8_t *pb = p->vmem + best->cur, *cb = r->vmem + v->cur;
                uint32_t rel = pos[0] - v->gpu, st = pos[1], n, c, fmt = pos[2], tag = fmt == 2u ? 0 : ELEM_S16;
                uint32_t eb = fmt == 2u ? 4 : 2, dims = pos[3] < 3 ? pos[3] : 3;
                float lo[3] = { 3e38f, 3e38f, 3e38f }, hi[3] = { -3e38f, -3e38f, -3e38f }, d0[3] = { 0, 0, 0 };
                float size = 0, worst = 0, side = 0, shift = 0;
                if ((fmt == 2u || fmt == 1u || fmt == 5u) && dims >= 2 && st) {
                    for (n = 0; rel + n * st + eb * dims <= shown; n++)
                        for (c = 0; c < dims; c++) {
                            float a = elem_get(pb, (rel + n * st + eb * c) | tag), x = elem_get(cb, (rel + n * st + eb * c) | tag);
                            float e;
                            if (!n) d0[c] = x - a;
                            e = fabsf(x - a - d0[c]);
                            if (e > worst || e != e) worst = e == e ? e : 3e38f;
                            if (x < lo[c]) lo[c] = x;
                            if (x > hi[c]) hi[c] = x;
                        }
                    for (c = 0; c < 3; c++) {
                        size += hi[c] > lo[c] ? hi[c] - lo[c] : 0;
                        if (hi[c] - lo[c] > side) side = hi[c] - lo[c];
                        if (fabsf(d0[c]) > shift) shift = fabsf(d0[c]);
                    }
                    if (!solid && worst > 0.1f * size + 1e-3f) { s_vwhy[4]++; continue; }
                    /* A model packed in shorts is as it was made: a different one is another, not this one moved. A piece
                     * of ground come into view was blended from another and rose over the car. */
                    if (fmt != 2u && dims == 3) { s_vwhy[4]++; continue; }
                    /* All together, but by half its size or more: the next one of a row alike (a tile of ground come
                     * into view, paired with one gone out of it, was drawn there, stretched over what it hid). */
                    if (shift > (solid ? 0.9f : 0.5f) * side) {
                        /* ... unless it is the only one of its kind in both frames: the race's arrow is carried
                         * along with the camera, at speed by more than its own size each step. Left where the new
                         * frame has it, it jumped away from the camera and back. */
                        if (!solid || ci - c0 != 1 || p1 - p0 != 1 || shift > 5.0f) { s_vwhy[4]++; continue; }
                    }
                }
            }
            /* The frame before's bytes, kept with this frame: that record is reused while this one is shown. */
            {
                size_t at2 = (r->vmem_len + 15) & ~(size_t)15;
                if (!(g = rec_grow(r->vmem, &r->vmem_cap, at2 + v->len, 1))) return;
                r->vmem = (uint8_t *)g;
                v = &r->vd[co[j]];
                memcpy(r->vmem + at2, p->vmem + best->cur, v->len);
                r->vmem_len = at2 + v->len;
                other_pictures((const UbConsts *)(r->arena + v->ubc), v, r->vmem + at2, r->vmem + v->cur, shown);
                v->prev = (uint32_t)at2;
                v->blend = 1;
                v->solid = (uint8_t)solid;
                r->stat_vblend++;
            }
        }
    }
    memcpy(r->vwhy, s_vwhy, sizeof s_vwhy);
}

static int placed_row(const UbConsts *u)
{
    int k;
    for (k = 0; k + 2 < 16; k++)
        if (!u->at[k][3] && !u->at[k + 1][3] && !u->at[k + 2][3] && rows_turn(u->def[k])) return k;
    return -1;
}

/* Things the title places with fixed attribute values, not constants: a race's arrow, and what it draws many of (signs,
 * people's parts). With only the camera taken a step back, the arrow, carried along with it, was drawn a step ahead of
 * it: at every step it jumped away, smaller, and back. Each is the nearest of its kind in the frame before; the only
 * one of its kind may be further off. What stands has itself: two walls meeting at a corner are at one place, turned
 * differently, and one was drawn along the other for an image. */
static void placed_was(Rec *r, const Rec *p)
{
    static uint32_t *co, *po;
    static size_t co_cap, po_cap, taken_cap;
    static uint8_t *taken;              /* 0: no place, or another's by now; else its row + 1 */
    size_t ci, p0 = 0, p1 = 0, n;
    void *g;
    r->nplaced = 0;
    if (!p || r->cut || !r->nvd || !p->nvd || !vd_order(p, &po, &po_cap) || !vd_order(r, &co, &co_cap)) return;
    if (!(g = rec_grow(taken, &taken_cap, p->nvd, 1))) return;
    taken = (uint8_t *)g;
    for (n = 0; n < p->nvd; n++) taken[n] = (uint8_t)(placed_row((const UbConsts *)(p->arena + p->vd[po[n]].ubc)) + 1);
    for (n = 0; n < 2 * r->nvd; n++) {      /* first what stands, then what moved */
        const VDraw *v = &r->vd[co[ci = n % r->nvd]];
        const UbConsts *u = (const UbConsts *)(r->arena + v->ubc), *best = NULL;
        size_t at = 0, q;
        int row = placed_row(u), only, c;
        float best_d = 3e38f, turn = 0;
        if (!ci) p1 = 0;
        if (!ci || r->vd[co[ci - 1]].key != v->key) {
            for (p0 = p1; p0 < p->nvd && p->vd[po[p0]].key < v->key; p0++) ;
            for (p1 = p0; p1 < p->nvd && p->vd[po[p1]].key == v->key; p1++) ;
        }
        if (row < 0 || p0 == p1) continue;
        for (q = p0; q < p1 && memcmp(((const UbConsts *)(p->arena + p->vd[po[q]].ubc))->def[row], u->def[row], 48); q++) ;
        if (q < p1) { taken[q] = 0; continue; }
        if (n < r->nvd) continue;
        only = p1 - p0 == 1 && (ci + 1 == r->nvd || r->vd[co[ci + 1]].key != v->key) && (!ci || r->vd[co[ci - 1]].key != v->key);
        for (q = p0; q < p1; q++) {
            const UbConsts *w = (const UbConsts *)(p->arena + p->vd[po[q]].ubc);
            float d = 0, a = 0;
            if (taken[q] != row + 1) continue;
            for (c = 0; c < 12; c++) {
                float x = u->def[row][c] - w->def[row][c];
                *(c % 4 == 3 ? &d : &a) += x * x;
            }
            if (d <= (only ? 25.0f : 1.0f) && d + a < best_d) { best_d = d + a; best = w; at = q; }
        }
        if (!best) continue;
        taken[at] = 0;
        if (!(g = rec_grow(r->placed, &r->placed_cap, r->nplaced + 1, sizeof *r->placed))) return;
        r->placed = (Placed *)g;
        {
            Placed *o = &r->placed[r->nplaced++];
            o->ubc = v->ubc;
            o->row = (uint32_t)row;
            memcpy(o->was, best->def[row], 48);
            for (c = 0; c < 3; c++) turn += u->def[row + c][0] * best->def[row + c][0] + u->def[row + c][1] * best->def[row + c][1] +
                                            u->def[row + c][2] * best->def[row + c][2];
            if (turn < 0.82f * 3)       /* spun far: as the frame has it (pair_set) */
                for (c = 0; c < 3; c++) memcpy(o->was + 4 * c, u->def[row + c], 12);
        }
    }
    /* in the order they are drawn, as the replay meets them */
    for (n = 1; n < r->nplaced; n++) {
        Placed x = r->placed[n];
        size_t j = n;
        for (; j && r->placed[j - 1].ubc > x.ubc; j--) r->placed[j] = r->placed[j - 1];
        r->placed[j] = x;
    }
}

/* Lights the title places on the screen itself (x, y, z, 1/w), so that no matrix says how they move. Flares (pinned):
 * one list of quads. Just before it draws the same number of marks, each at its lamp and behind what hides it: the
 * visibility mask, which each flare looks up at its mark (its first three texture coordinates, in pixels). The three
 * move together: a mark that moved without its flare's look-up, or stayed while the lamp's own housing moved over
 * it, was missed, and the lamp blinked. Pools: light on the road and walls, each a fan of quads round its first
 * point; what it looks up (the depth there, and where that is in the light) is linear over the screen. Drawn where
 * the new frame has them, they jumped along the road and back with every step. */
typedef struct Light {
    size_t pos;                     /* in vmem: its first point */
    uint32_t draw, stride, points;
    float c[4], width;
    float to[4], scale;             /* where it was a step earlier, on the frame before's screen */
    const struct Light *was;        /* what it was then, if there */
    uint8_t rgb[3], used, seen;
} Light;
typedef struct { Light *l; size_t n, cap; float half_w, half_h; } Lights;

static int light_draw(const UbConsts *u, int pin)
{
    uint32_t k;
    if (u->at[0][2] != 2u || u->at[0][3] != 4u || u->at[0][1] < 16) return 0;
    if (pin) return 1;
    for (k = 9; k < 13; k++) if (u->at[k][2] != 2u || u->at[k][3] != (k == 9 ? 2u : 3u)) return 0;
    return u->at[3][2] == 0 && u->at[3][3] == 4u;
}

static void lights_of(const Rec *r, int pin, Lights *f)
{
    size_t n;
    f->n = 0;
    for (n = 0; n < r->nvd; n++) {
        const VDraw *v = &r->vd[n];
        const UbConsts *u = (const UbConsts *)(r->arena + v->ubc);
        uint32_t rel = u->at[0][0] - v->gpu, st = u->at[0][1], i = 0, k, c, points;
        const uint8_t *pos = r->vmem + v->cur + rel;
        if (v->pin != pin || !light_draw(u, pin) || rel >= v->len) continue;
        f->half_w = 1.0f / u->map[0];
        f->half_h = 1.0f / u->map[1];
        points = (v->len - rel) / st / 4 * 4;
        while (i < points) {
            float lo[4], hi[4];
            uint32_t first = i, col = u->at[3][0] - v->gpu + i * u->at[3][1];
            Light *l;
            void *g = rec_grow(f->l, &f->cap, f->n + 1, sizeof *f->l);
            if (!g) return;
            f->l = (Light *)g;
            l = &f->l[f->n++];
            memset(l, 0, sizeof *l);
            memcpy(lo, pos + i * st, 16);
            memcpy(hi, lo, 16);
            do i += 4; while (!pin && i < points && !memcmp(pos + i * st, pos + first * st, 16));
            for (k = first; k < i; k++)
                for (c = 0; c < 4; c++) {
                    float x = ((const float *)(pos + k * st))[c];
                    if (x < lo[c]) lo[c] = x;
                    if (x > hi[c]) hi[c] = x;
                }
            for (c = 0; c < 4; c++) l->to[c] = l->c[c] = 0.5f * (lo[c] + hi[c]);
            l->width = hi[0] - lo[0];
            l->scale = 1.0f;
            l->pos = v->cur + rel + (size_t)first * st;
            l->draw = (uint32_t)n;
            l->stride = st;
            l->points = i - first;
            if (u->at[3][3] == 4u && u->at[3][2] == 0 && col + 3 <= v->len) memcpy(l->rgb, r->vmem + v->cur + col, 3);
        }
    }
}

/* The spot at `at` on the screen of camera `now`, on the screen of camera `was`; 0 if behind it. */
static int seen_from(const float *now, const float *was, float half_w, float half_h, const float at[4], float out[4])
{
    double m[3][4], x = (at[0] - half_w) / half_w, y = (half_h - at[1]) / half_h, w = 1.0 / at[3], p[3], c[4];
    int i, j, k;
    for (j = 0; j < 3; j++) { m[0][j] = now[j]; m[1][j] = now[4 + j]; m[2][j] = now[12 + j]; }
    m[0][3] = x * w - now[3]; m[1][3] = y * w - now[7]; m[2][3] = w - now[15];
    for (i = 0; i < 3; i++) {
        int big = i;
        for (j = i + 1; j < 3; j++) if (fabs(m[j][i]) > fabs(m[big][i])) big = j;
        if (fabs(m[big][i]) < 1e-9) return 0;
        for (k = 0; k < 4; k++) { double t = m[i][k]; m[i][k] = m[big][k]; m[big][k] = t; }
        for (j = 0; j < 3; j++) {
            double s = j == i ? 0 : m[j][i] / m[i][i];
            for (k = i; k < 4; k++) m[j][k] -= s * m[i][k];
        }
    }
    for (i = 0; i < 3; i++) p[i] = m[i][3] / m[i][i];
    for (i = 0; i < 4; i++) c[i] = was[4 * i] * p[0] + was[4 * i + 1] * p[1] + was[4 * i + 2] * p[2] + was[4 * i + 3];
    if (!(c[3] > 0.0)) return 0;
    out[0] = (float)(half_w + c[0] / c[3] * half_w);
    out[1] = (float)(half_h - c[1] / c[3] * half_h);
    out[2] = (float)(c[2] / c[3]);
    out[3] = (float)(1.0 / c[3]);
    return 1;
}

typedef struct { float cost; uint32_t now, was; } LightPair;
static int light_pair_cmp(const void *a, const void *b)
{
    const LightPair *x = (const LightPair *)a, *y = (const LightPair *)b;
    return x->cost < y->cost ? -1 : x->cost > y->cost ? 1 : x->now < y->now ? -1 : x->now > y->now;
}

/* Where each light was a step earlier. A lamp stands still in the world: where the camera then saw the spot it is at
 * now. One on a car is near the line from there to where it is now, or some way off that (a car coming the other way,
 * or spinning): the nearest alike there, each taken once. One found nowhere came on: if close, it goes with a light
 * beside it, or stays where it is on the screen. Taken for a lamp, a brake light lit the road behind its car. */
static void lights_was(Lights *f, Lights *b, const float *now, const float *was)
{
    static LightPair *pair;
    static size_t cap;
    float unit = f->half_w * sqrtf(now[0] * now[0] + now[1] * now[1] + now[2] * now[2]);    /* pixels, times 1/w */
    size_t n = 0, k, i, o;
    for (i = 0; i < f->n; i++) {
        Light *l = &f->l[i];
        float dx, dy, near2, lo, hi;
        if (!(l->c[3] > 0.0f)) continue;
        l->seen = (uint8_t)seen_from(now, was, f->half_w, f->half_h, l->c, l->to);
        if (!l->seen) memcpy(l->to, l->c, sizeof l->to);
        dx = l->c[0] - l->to[0]; dy = l->c[1] - l->to[1];
        near2 = 2.5f * unit * l->c[3]; near2 *= near2;
        lo = fminf(l->c[3], l->to[3]); hi = fmaxf(l->c[3], l->to[3]);
        for (o = 0; o < b->n; o++) {
            const Light *e = &b->l[o];
            float ex = e->c[0] - l->to[0], ey = e->c[1] - l->to[1], s, d;
            int alike = abs(e->rgb[0] - l->rgb[0]) + abs(e->rgb[1] - l->rgb[1]) + abs(e->rgb[2] - l->rgb[2]) <= 48;
            void *g;
            if (e->c[3] < 0.7f * lo || e->c[3] > 1.4f * hi) continue;
            s = dx * dx + dy * dy > 0.0f ? (ex * dx + ey * dy) / (dx * dx + dy * dy) : 0.0f;
            s = s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
            ex -= s * dx; ey -= s * dy;
            d = ex * ex + ey * ey;
            if (!(d < 36.0f && e->c[3] >= 0.85f * lo && e->c[3] <= 1.15f * hi) && !(alike && d < near2)) continue;
            if (!(g = rec_grow(pair, &cap, n + 1, sizeof *pair))) return;
            pair = (LightPair *)g;
            pair[n].cost = d + s + (alike ? 0.0f : 36.0f);  /* s: of two as near the line, the one that stood still */
            pair[n].now = (uint32_t)i;
            pair[n++].was = (uint32_t)o;
        }
    }
    if (n) qsort(pair, n, sizeof *pair, light_pair_cmp);
    for (k = 0; k < n; k++) {
        Light *l = &f->l[pair[k].now], *e = &b->l[pair[k].was];
        if (l->was || e->used) continue;
        l->was = e;
        e->used = 1;
        memcpy(l->to, e->c, sizeof l->to);
        if (e->width > 0.5f * l->width && e->width < 2.0f * l->width) l->scale = e->width / l->width;
    }
    /* A pool cut off at the camera has its middle anywhere: the next left over of its colour. */
    for (i = 0; i < f->n; i++) {
        Light *l = &f->l[i];
        for (o = 0; o < b->n && !l->was; o++) {
            Light *e = &b->l[o];
            if (e->used || !(fmaxf(l->width, e->width) > 4.0f * f->half_w) ||
                abs(e->rgb[0] - l->rgb[0]) + abs(e->rgb[1] - l->rgb[1]) + abs(e->rgb[2] - l->rgb[2]) > 6) continue;
            l->was = e;
            e->used = 1;
            memcpy(l->to, e->c, sizeof l->to);
        }
    }
    for (i = 0; i < f->n; i++) {
        Light *l = &f->l[i];
        float best = 3.0f * unit * l->c[3], off[2] = { 0, 0 };
        if (l->was || !(unit * l->c[3] > 20.0f)) continue;
        if (l->seen && (l->to[0] < 0.0f || l->to[1] < 0.0f || l->to[0] > 2.0f * f->half_w || l->to[1] > 2.0f * f->half_h))
            continue;                       /* a lamp come into view */
        for (o = 0; o < f->n; o++) {
            const Light *e = &f->l[o];
            float d = hypotf(e->c[0] - l->c[0], e->c[1] - l->c[1]);
            if (!e->was || d >= best || e->c[3] < 0.8f * l->c[3] || e->c[3] > 1.25f * l->c[3]) continue;
            best = d;
            off[0] = e->to[0] - e->c[0]; off[1] = e->to[1] - e->c[1];
        }
        memcpy(l->to, l->c, sizeof l->to);
        l->to[0] += off[0]; l->to[1] += off[1];
    }
}

/* What the float `rel` bytes from a point's position is at x, y on the screen, of the light whose points start at p. */
static float light_at(const uint8_t *p, uint32_t stride, uint32_t points, int rel, float x, float y)
{
#define PT(k, o) (*(const float *)(p + (size_t)(k) * stride + (o)))
    double best = 0, gx = 0, gy = 0;
    uint32_t k;
    for (k = 1; k + 1 < points; k++) {
        double bx = PT(k, 0) - PT(0, 0), by = PT(k, 4) - PT(0, 4), bv = PT(k, rel) - PT(0, rel);
        double dx = PT(k + 1, 0) - PT(0, 0), dy = PT(k + 1, 4) - PT(0, 4), dv = PT(k + 1, rel) - PT(0, rel);
        double det = bx * dy - by * dx;
        if (!(fabs(det) > best)) continue;
        best = fabs(det);
        gx = (bv * dy - dv * by) / det;
        gy = (dv * bx - bv * dx) / det;
    }
    return (float)(PT(0, rel) + gx * (x - PT(0, 0)) + gy * (y - PT(0, 4)));
#undef PT
}

/* A pool the camera drives over is cut off at the camera: its outline (o, of `had` points) is another shape a step later
 * (at, of `points`), and moved back whole it lit another stretch of road: the light went out for an image. Point k then
 * starts from the old outline: point by point, a corner more from the last; one with fewer from a square round it,
 * turned to have the least way to go. */
static void light_outline(const uint8_t *o, uint32_t had, const uint8_t *at, uint32_t points, uint32_t stride, uint32_t k, float out[4])
{
#define PO(b, k) ((const float *)((b) + (size_t)(k) * stride))
    float lo[4], hi[4], best = 3.0e38f;
    uint32_t c, j, way, turn;
    if (had <= points) {
        memcpy(out, PO(o, k % 4 == 0 ? 0 : k < had ? k : had - 1), 16);
        return;
    }
    memcpy(lo, PO(o, 0), 16); memcpy(hi, lo, 16);
    for (j = 1; j < had; j++)
        for (c = 0; c < 4; c++) { lo[c] = fminf(lo[c], PO(o, j)[c]); hi[c] = fmaxf(hi[c], PO(o, j)[c]); }
    for (way = 1; way < 4; way += 2)
        for (turn = 0; turn < 4; turn++) {
            float d = 0, to[2] = { 0, 0 };
            for (j = 0; j < 4; j++) {
                uint32_t q = (turn + way * j) & 3;
                float x = q == 1 || q == 2 ? hi[0] : lo[0], y = q >= 2 ? hi[1] : lo[1];
                d += hypotf(PO(at, j)[0] - x, PO(at, j)[1] - y);
                if (j == (k < 4 ? k : k % 4 ? 3 : 0)) { to[0] = x; to[1] = y; }
            }
            if (d < best) { best = d; out[0] = to[0]; out[1] = to[1]; }
        }
    out[2] = 0.5f * (lo[2] + hi[2]);
    out[3] = 0.5f * (lo[3] + hi[3]);
#undef PO
}

static void lights_blend(Rec *r, const Rec *p)
{
    static Lights f, b;
    int pin;
    for (pin = 0; pin < 2; pin++) {
        size_t i = 0;
        const CSet *c;
        size_t n;
        for (n = 1; n < r->nvd; n++) {      /* marks move only with their flares, not as rec_vpair paired them */
            VDraw *m = &r->vd[n - 1];
            if (pin && r->vd[n].pin && !m->pin && m->len == r->vd[n].len) m->blend = 0;
        }
        if (!p || r->cut) continue;
        lights_of(r, pin, &f);
        if (!f.n || r->vd[f.l[0].draw].set < 0) continue;
        c = &r->sets[r->vd[f.l[0].draw].set];
        if (!c->lerp) continue;
        lights_of(p, pin, &b);
        lights_was(&f, &b, (const float *)(r->arena + c->cur) + 4 * FLARE_CAMERA, r->adj + c->adj + 4 * FLARE_CAMERA);
        while (i < f.n) {
            uint32_t draw = f.l[i].draw, k, a, q;
            VDraw *v = &r->vd[draw], *m = pin && draw && !v[-1].pin && v[-1].len == v->len ? v - 1 : NULL;
            const UbConsts *u = (const UbConsts *)(r->arena + v->ubc);
            size_t at = (r->vmem_len + 15) & ~(size_t)15;
            uint8_t *prev, *mark = NULL;
            void *g;
            if (m && ((const UbConsts *)(r->arena + m->ubc))->at[0][1] != u->at[0][1]) m = NULL;
            if (!(g = rec_grow(r->vmem, &r->vmem_cap, at + 2 * (size_t)v->len, 1))) return;
            r->vmem = (uint8_t *)g;
            prev = r->vmem + at;
            memcpy(prev, r->vmem + v->cur, v->len);
            if (m) memcpy(mark = prev + v->len, r->vmem + m->cur, v->len);
            r->vmem_len = at + (m ? 2 : 1) * (size_t)v->len;
            for (; i < f.n && f.l[i].draw == draw; i++) {
                const Light *l = &f.l[i];
                size_t rel = l->pos - v->cur;
                int cut = !pin && l->was && l->was->stride == l->stride &&
                          (l->points != l->was->points || fmaxf(l->width, l->was->width) > 4.0f * f.half_w);
                for (k = 0; k < l->points; k++) {
                    size_t pt = rel + (size_t)k * l->stride;
                    float *x = (float *)(prev + pt);
                    if (cut) light_outline(p->vmem + l->was->pos, l->was->points, r->vmem + l->pos, l->points, l->stride, k, x);
                    for (a = 0; a < 4 && !cut; a++) x[a] = l->to[a] + (x[a] - l->c[a]) * (a < 2 ? l->scale : 1.0f);
                    for (a = 0; m && a < 4; a++) ((float *)(mark + pt))[a] += l->to[a] - l->c[a];
                    for (a = 9; a < 13; a++) {
                        int to = (int)(u->at[a][0] - u->at[0][0]);
                        if (pin && a < 12 && m && u->at[a][2] == 2u && u->at[a][3] == 2u && pt + to + 8 <= v->len) {
                            *(float *)(prev + pt + to) += l->to[0] - l->c[0];
                            *(float *)(prev + pt + to + 4) += l->to[1] - l->c[1];
                        }
                        /* What the light looked up then; one that was not there, what it does now where it is. */
                        for (q = 0; !pin && q < u->at[a][3]; q++) {
                            const uint8_t *cur = r->vmem + l->pos;
                            float *y = (float *)(prev + pt + to + 4 * q);
                            if (l->was) *y = light_at(p->vmem + l->was->pos, l->stride, l->was->points, to + 4 * (int)q, x[0], x[1]);
                            else if (a == 9) *y = light_at(cur, l->stride, l->points, to + 4 * (int)q, x[0], x[1]);
                        }
                    }
                }
            }
            v->prev = (uint32_t)at;
            v->blend = v->solid = 1;
            if (m) { m->prev = (uint32_t)(at + v->len); m->blend = m->solid = 1; }
        }
    }
}

/* Particles (smoke, sparks) hold where, when and how fast each set out; their program works out the rest from the
 * clock of their source, one constant. That is all that moves them. Sources pair badly (each changes its number of
 * particles with nearly every step): one took another's clock, and its sparks another age and colour for an image.
 * Colour and size change along a line from when the particle set out, or was given its next line: before that they
 * stay as they were there (the glitter of a broken lamp, given one each step, went on past white to blue). One not in
 * the frame before (none there goes sideways as fast) has yet to set out, and is not shown until it has. Before it set out one stands still: many are given
 * a new start each step, and with only the clock taken back they stood a step ahead of the camera. Beside it, those of
 * a lamp knocked over were a yellow disc in the sky. So the start goes back with the clock, along their way. */
#define PARTICLE_CLOCK 112
#define PARTICLE_NEAR 117       /* its w goes along with the camera */
static int particle_draw(const UbConsts *u)
{
    static const uint8_t is[7][2] = { { 2, 4 }, { 2, 3 }, { 0, 4 }, { 2, 4 }, { 2, 4 }, { 0, 4 }, { 0, 4 } };
    int k = 0;
    while (k < 7 && u->at[k][1] == 72 && u->at[k][2] == is[k][0] && u->at[k][3] == is[k][1]) k++;
    return k == 7;
}

/* ponytail: looks through every particle for each new one; sort them if a frame ever has many thousands */
static int particle_was(const Rec *p, const float *speed)
{
    size_t n;
    for (n = 0; p && n < p->nvd; n++) {
        const VDraw *v = &p->vd[n];
        const UbConsts *u = (const UbConsts *)(p->arena + v->ubc);
        size_t at = u->at[1][0] - v->gpu;
        if (!particle_draw(u)) continue;
        for (; at + 12 <= v->len; at += 4 * 72) {
            const float *s = (const float *)(p->vmem + v->cur + at);
            if (s[0] == speed[0] && s[2] == speed[2]) return 1;
        }
    }
    return 0;
}

static void particles_was(Rec *r, const Rec *p)
{
    /* The title's own step, however unevenly the two frames came: its clock goes on by that. */
    const float step = (float)((double)(s_step_qpc ? s_step_qpc : r->period) / (double)qpf());
    size_t n;
    if (!r->adj) return;
    for (n = 0; n < r->nvd; n++) {
        VDraw *v = &r->vd[n];
        const UbConsts *u = (const UbConsts *)(r->arena + v->ubc);
        CSet *c = v->set >= 0 ? &r->sets[v->set] : NULL;
        const float *cur;
        float *adj;
        int point = 0, unborn = 0;
        if (!c || !c->lerp || !particle_draw(u)) continue;
        v->blend = 0;
        cur = (const float *)(r->arena + c->cur) + 4 * PARTICLE_CLOCK;
        adj = r->adj + c->adj + 4 * PARTICLE_CLOCK;
        memcpy(adj, cur, (CSET_FLOATS - 4 * PARTICLE_CLOCK) * sizeof *adj);
        adj[3] -= step;
        if (c->paired) {
            const float *raw = (const float *)(p->arena + p->sets[c->partner].cur) + 4 * PARTICLE_NEAR;
            adj[4 * (PARTICLE_NEAR - PARTICLE_CLOCK) + 3] = raw[3];
        }
        {
            size_t at = (r->vmem_len + 15) & ~(size_t)15, pt = u->at[0][0] - v->gpu;
            void *g = rec_grow(r->vmem, &r->vmem_cap, at + v->len, 1);
            if (!g) return;
            r->vmem = (uint8_t *)g;
            memcpy(r->vmem + at, r->vmem + v->cur, v->len);
            for (; pt + 72 <= v->len; pt += 72, point++) {
                float *line = (float *)(r->vmem + at + pt + (u->at[3][0] - u->at[0][0]));
                float *slope = (float *)(r->vmem + at + pt + (u->at[4][0] - u->at[0][0]));
                if (!(point & 3)) unborn = 0;
                if (((const float *)(r->vmem + v->cur + pt))[3] <= cur[3] - 0.5f * step) continue;
                if (!(point & 3)) unborn = !particle_was(p, (const float *)(r->vmem + v->cur + pt + (u->at[1][0] - u->at[0][0])));
                if (!unborn) {
                    float *pos = (float *)(r->vmem + at + pt);
                    const float *speed = (const float *)(r->vmem + v->cur + pt + (u->at[1][0] - u->at[0][0]));
                    int e;
                    for (e = 0; e < 3; e++) pos[e] -= (speed[e] - cur[e] * step) * step;
                    pos[3] -= step;
                }
                line[0] += slope[0] * step;
                line[1] = unborn ? NAN : line[1] + slope[1] * step;     /* its size: NAN is none (rec_vblend) */
                if (unborn) slope[1] = NAN;
                v->blend = v->solid = 1;
            }
            if (!v->blend) continue;
            v->prev = (uint32_t)at;
            r->vmem_len = at + v->len;
        }
    }
}

/* Before a replay at t: the blended vertex bytes of every draw that has them, written over its own in vbuf. */
static int rec_vblend(Rec *r, float t, SDL_GPUCommandBuffer *c)
{
    static SDL_GPUTransferBuffer *tb;
    static uint32_t cap;
    uint32_t need = 0, at = 0;
    size_t n;
    uint8_t *m;
    SDL_GPUCopyPass *cp;
    for (n = 0; n < r->nvd; n++) if (r->vd[n].blend) need += (r->vd[n].len + 15) & ~15u;
    if (!need) return 1;
    if (need > cap) {
        SDL_GPUTransferBufferCreateInfo ci = { SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, 0, 0 };
        if (tb) SDL_ReleaseGPUTransferBuffer(s_dev, tb);
        cap = need + need / 2;
        ci.size = cap;
        if (!(tb = SDL_CreateGPUTransferBuffer(s_dev, &ci))) { cap = 0; return 0; }
    }
    if (!(m = (uint8_t *)SDL_MapGPUTransferBuffer(s_dev, tb, true))) return 0;
    for (n = 0; n < r->nvd; n++) {
        const VDraw *v = &r->vd[n];
        const uint8_t *pb, *cb;
        uint8_t *o;
        if (!v->blend) continue;
        pb = r->vmem + v->prev;
        cb = r->vmem + v->cur;
        o = m + at;
        memcpy(o, cb, v->len);
        {
            const uint32_t *offs;
            uint32_t f, floats = float_offsets(r, v, &offs);
            for (f = 0; f < floats; f++) {
                float a = elem_get(pb, offs[f]), b = elem_get(cb, offs[f]);
                if (v->solid || !float_jumps(a, b)) elem_set(o, offs[f], a == a ? a + (b - a) * t : t < 1 ? 0 : b);
            }
        }
        at += (v->len + 15) & ~15u;
    }
    SDL_UnmapGPUTransferBuffer(s_dev, tb);
    if (!(cp = SDL_BeginGPUCopyPass(c))) return 0;
    at = 0;
    for (n = 0; n < r->nvd; n++) {
        const VDraw *v = &r->vd[n];
        SDL_GPUTransferBufferLocation from;
        SDL_GPUBufferRegion to;
        if (!v->blend) continue;
        from.transfer_buffer = tb; from.offset = at;
        to.buffer = r->vbuf; to.offset = v->gpu; to.size = v->len;
        SDL_UploadToGPUBuffer(cp, &from, &to, false);
        at += (v->len + 15) & ~15u;
    }
    SDL_EndGPUCopyPass(cp);
    return 1;
}

static void rec_snapshot(Rec *r, int slot);

/* RECOMP_INTERP_DUMP=<file> (diagnostic): at every flip while <file>.req exists, the flip's constant sets and the
 * frame before's go to <file>.NNN: per frame int32 count, then per set u64 key, key2, int32 partner (-1: none),
 * u8 keyed, lerp, paired, moved, then the 768 floats and the 768 it blends from. */
static void rec_dump(const Rec *r, const Rec *p)
{
    static const char *path = (const char *)-1;
    char req[512];
    FILE *f;
    int k;
    if (path == (const char *)-1) path = getenv("RECOMP_INTERP_DUMP");
    if (!path || !p || snprintf(req, sizeof req, "%s.req", path) <= 0 || !(f = fopen(req, "rb"))) return;
    fclose(f);
    {   /* <file>.NNN, one a flip for as long as <file>.req exists */
        static unsigned seq;
        char name[600];
        snprintf(name, sizeof name, "%s.%03u", path, seq);
        if (!(f = fopen(name, "wb"))) return;
        setvbuf(f, NULL, _IOFBF, 8 << 20);      /* or writing it slows the game out of what is being looked for */
        fprintf(stderr, "[DUMP] %u %lld\n", seq++, (long long)((double)qpc() * 1e6 / (double)qpf()));
    }
    for (k = 0; k < 2; k++) {
        const Rec *x = k ? r : p;
        int32_t n = (int32_t)x->nsets;
        size_t i;
        fwrite(&n, 4, 1, f);
        for (i = 0; i < x->nsets; i++) {
            const CSet *c = &x->sets[i];
            int32_t partner = c->paired ? c->partner : -1;
            fwrite(c->key, 8, 2, f); fwrite(&partner, 4, 1, f);
            fwrite(&c->keyed, 1, 1, f); fwrite(&c->lerp, 1, 1, f); fwrite(&c->paired, 1, 1, f); fwrite(&c->moved, 1, 1, f);
            fwrite(x->arena + c->cur, 4, CSET_FLOATS, f);
            if (c->lerp) fwrite(x->adj + c->adj, 4, CSET_FLOATS, f);
            else fwrite(x->arena + c->cur, 4, CSET_FLOATS, f);
        }
    }
    fclose(f);
}

/* The title copies its whole picture some ten times for each player's view, most with only that view drawn into
 * since the last copy, or nothing. The copy already holds the rest, so a replay copies just the rectangle drawn. */
static void rec_trim(Rec *r)
{
    struct { SDL_GPUTexture *dst, *src; uint32_t w, h; SDL_Rect drawn; } held[16];
    int n = 0, k;
    size_t i, j;
    for (i = 0; i < r->nitems; i++) {
        RecItem *it = &r->items[i];
        SDL_GPUTexture *to = it->kind == R_HOST ? (SDL_GPUTexture *)it->ht.colour : it->color;
        SDL_Rect drawn = {0, 0, 0, 0};
        int same = -1, all = it->kind != R_PASS || it->color_clear;
        if (it->unseen || it->kind == R_MIPS) continue;     /* the first level stays, and only that is trimmed */
        if (it->kind == R_COPY && !it->a && !it->b)
            for (k = 0; k < n; k++)
                if (held[k].dst == to && held[k].src == it->depth && held[k].w == it->w && held[k].h == it->h) same = k;
        if (same >= 0) {
            SDL_Rect whole = {0, 0, (int)it->w, (int)it->h};
            if (!SDL_GetRectIntersection(&held[same].drawn, &whole, &it->part)) it->part.w = it->part.h = 0;
            drawn = it->part;
            all = 0;
        }
        for (j = 0; it->kind == R_PASS && !all && j < it->nops; j++) {
            const Op *o = &r->ops[it->op0 + j];
            if ((o->kind == OP_DRAW || o->kind == OP_DRAWI) && o->sc.w > 0 && o->sc.h > 0)
                SDL_GetRectUnion(&drawn, &o->sc, &drawn);
        }
        for (k = 0; k < n; k++) {
            if (k != same && (held[k].dst == to || (all && held[k].src == to) || (it->kind == R_PASS && held[k].src == it->depth))) {
                held[k--] = held[--n];
                if (same == n) same = k + 1;
            } else if (held[k].src == to) SDL_GetRectUnion(&held[k].drawn, &drawn, &held[k].drawn);
        }
        if (same >= 0) held[same].drawn = (SDL_Rect){0, 0, 0, 0};
        else if (it->kind == R_COPY && !it->a && !it->b && to != it->depth && n < (int)SDL_arraysize(held)) {
            held[n].dst = to; held[n].src = it->depth; held[n].w = it->w; held[n].h = it->h;
            held[n++].drawn = (SDL_Rect){0, 0, 0, 0};
        }
    }
}

/* What the title draws for its next frame (small moving textures, a copy of the screen) is left out of the replays:
 * from the last item back, all that no later one reads before it is written over, and is not the picture itself. */
static void rec_unseen(Rec *r)
{
    SDL_GPUTexture *read[128], *seen[256] = { 0 };      /* seen: by address, already in `read` */
    int n = 0, k;
    size_t i, j;
    uint32_t q;
#define READS(t) do { SDL_GPUTexture *t_ = (t); for (k = 0; k < n && read[k] != t_; k++) ; \
        if (k == n && t_) { if (n == (int)SDL_arraysize(read)) goto many; read[n++] = t_; } } while (0)
    READS(r->final.tex);
    for (i = r->nitems; i-- > 0; ) {
        RecItem *it = &r->items[i];
        SDL_GPUTexture *to = it->kind == R_HOST ? (SDL_GPUTexture *)it->ht.colour : it->color;
        for (k = 0; k < n && read[k] != to && (it->kind != R_PASS || !it->depth || read[k] != it->depth); k++) ;
        if (k == n) { it->unseen = 1; continue; }
        if (it->over) {
            read[k] = read[--n];
            memset(seen, 0, sizeof seen);
        }                                   /* else it goes on from what its target holds */
        READS(it->kind == R_HOST ? (SDL_GPUTexture *)it->ht.depth : it->depth);
        for (j = 0; it->kind == R_PASS && j < it->nops; j++) {
            const Op *o = &r->ops[it->op0 + j];
            const SDL_GPUTextureSamplerBinding *b = (const SDL_GPUTextureSamplerBinding *)(r->arena + o->a);
            if (o->kind != OP_SAMPLERS) continue;
            for (q = 0; q < o->b; q++) {
                SDL_GPUTexture *t = b[q].texture, **s = &seen[((uintptr_t)t >> 4 ^ (uintptr_t)t >> 12) & 255];
                size_t w;
                if (*s == t) continue;
                *s = t;
                for (w = 0; w < i; w++)         /* only what an earlier item draws matters */
                    if (t == r->items[w].depth ||
                        t == (r->items[w].kind == R_HOST ? (SDL_GPUTexture *)r->items[w].ht.colour : r->items[w].color)) break;
                if (w < i) READS(t);
            }
        }
    }
    return;
many:
    for (i = 0; i < r->nitems; i++) r->items[i].unseen = 0;
#undef READS
}

/* Matching a kept frame with the one before it took a quarter of the drawing thread's time, so it has its own
 * thread. That reads both records and writes only the new one's sets, vertex copies and lists. The drawing thread
 * starts it at a flip, shows only the pair before until it is done, and takes the new pair itself (match_take):
 * s_rec_act and the rest are never touched here. */
static struct { Rec *r; const Rec *p; SDL_Semaphore *go, *done; } s_mt;

static void match_frame(Rec *r, const Rec *p)
{
    /* RECOMP_INTERP_ONLY=c|v (diagnostic): blend only constants, only vertex bytes, or nothing (n). */
    static const char *only = (const char *)-1;
    if (only == (const char *)-1) only = getenv("RECOMP_INTERP_ONLY");
    rec_sets(r);
    if (r->bad) return;
    rec_unseen(r);
    rec_trim(r);
    rec_pair(r, only && (*only == 'v' || *only == 'n') ? NULL : p);
    rec_vpair(r, only && (*only == 'c' || *only == 'n') ? NULL : p);
    lights_blend(r, only && *only == 'n' ? NULL : p);
    placed_was(r, only && *only == 'n' ? NULL : p);
    shades_was(r, only && *only == 'n' ? NULL : p);
    if (p && !r->cut && !(only && (*only == 'v' || *only == 'n'))) particles_was(r, p);
    rec_dump(r, p);
}

static int SDLCALL match_run(void *unused)
{
    (void)unused;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    for (;;) {
        SDL_WaitSemaphore(s_mt.go);
        match_frame(s_mt.r, s_mt.p);
        SDL_SignalSemaphore(s_mt.done);
    }
}

static void match_start(Rec *r, const Rec *p)
{
    static int threaded = -1;
    if (threaded < 0) {
        SDL_Thread *th = NULL;
        s_mt.go = SDL_CreateSemaphore(0);
        s_mt.done = SDL_CreateSemaphore(0);
        if (s_mt.go && s_mt.done && (th = SDL_CreateThread(match_run, "match", NULL)) != NULL) SDL_DetachThread(th);
        threaded = th != NULL;
    }
    s_mt.r = r;
    s_mt.p = p;
    s_match = (int)(r - s_rec);
    if (threaded) { SDL_SignalSemaphore(s_mt.go); return; }
    match_frame(r, p);
    if (s_mt.done) SDL_SignalSemaphore(s_mt.done);
}

/* The matched frame, if it is ready (or once it is): the next pair to show. */
static void match_take(int wait)
{
    int w = s_match;
    if (w < 0) return;
    if (s_mt.done) {
        if (wait) SDL_WaitSemaphore(s_mt.done);
        else if (!SDL_TryWaitSemaphore(s_mt.done)) return;
    }
    s_match = -1;
    if (s_rec[w].bad) { WHY(6); return; }
    s_rec[w].valid = 1;
    s_rec_last = w;
    if (s_rec_act < 0) s_rec_act = w;
    else s_rec_pend = w;
}

/* At a flip: the frame just drawn is complete. */
static void rec_end(const Surface *final)
{
    Rec *r = &s_rec[s_rec_w];
    const Rec *p;
    int64_t flip = qpc(), now = flip, freq = qpf(), tick, step;
    match_take(1);
    p = s_rec_last >= 0 && s_rec[s_rec_last].valid ? &s_rec[s_rec_last] : NULL;
    SDL_LockSpinlock(&s_tick_lock);
    tick = s_tick_qpc;
    step = s_step_qpc;
    SDL_UnlockSpinlock(&s_tick_lock);
    /* A slow step's frame can come just after the next step began. It is still the one missing between the previous
     * frame's and this: taken for the new step's, it stood a step too late and the next had no time left, and the
     * picture stopped and leapt. */
    if (step && p && tick <= now && now - tick < step / 2 && s_flip_avg > step / 2 &&
        tick - p->t_frame > step * 3 / 2 && tick - p->t_frame < step * 5 / 2) { tick -= step; }
    /* A step that began after the previous frame's and not in the future: else the flip time. */
    if (tick && tick <= now && (!p || tick > p->t_frame)) now = tick;
    else step = 0;
    s_flip_moment = now;
    /* A frame that took more than 133 ms (a load in the middle of it) is not kept: its targets are a new
     * scene's, and keeping it here, as the title starts to catch up, slowed the catch-up. */
    if (s_rec_live && flip - s_rec_begun > freq * 2 / 15) { s_rec_live = 0; rec_invalidate(); }
    if (!s_rec_live) { s_rec_last = -1; return; }
    copy_end();
    flush_batch();
    s_rec_live = 0;
    if (r->bad || !final || !final->tex) { WHY(r->bad ? 6 : 7); s_rec_last = -1; return; }
    r->final = *final;
    r->t_frame = now;
    /* The display waits this long after a step begins for its frame; a slow frame raises it at once, and it
     * comes back down over a few seconds. */
    if (step) {
        s_flip_lat -= s_flip_lat / 128;
        if (flip - now > s_flip_lat) s_flip_lat = flip - now;
        if (s_flip_lat > step * 3 / 2) s_flip_lat = step * 3 / 2;
        s_flip_avg += ((flip - now < step ? flip - now : step) - s_flip_avg) / 8;
    }
    /* The time between the two frames: whole steps when the title says when they began. */
    r->period = p ? now - p->t_frame : freq / 30;
    if (step > 0 && p) r->period = (int64_t)((double)r->period / (double)step + 0.5) * step;
    if (r->period < freq / 120) r->period = freq / 120;
    if (r->period > freq / 10) r->period = freq / 10;
    rec_snapshot(r, s_rec_w);
    s_rec_last = -1;                        /* until it is matched (match_take) */
    if (r->bad) return;
    /* A next pair the display never reached is dropped for the newer one: its record is free for the next frame. */
    if (s_rec_pend >= 0) { s_rec_act = s_rec_pend; s_rec_pend = -1; }
    match_start(r, p);
}

/* For each render target a kept frame touches: a stand-in its replays draw into, and a snapshot of the
 * title's target as the frame left it. The title starts drawing its next frame into its own targets as soon
 * as its next step begins, so a replay reads the snapshot, never the target, and frames can be made at any
 * time. Depth buffers get no snapshot: a replay clears the stand-in where it first uses one. */
typedef struct { SDL_GPUTexture *real, *tex, *snap[REC_N]; uint32_t written; SDL_GPUTextureCreateInfo ci; } Scratch;
static Scratch s_scratch[128];
static int s_scratch_n;
static uint32_t s_replay = 1;
static int s_view_slot;                 /* the record whose snapshots a replay reads */

/* Stand-ins and snapshots of textures that went, kept for the next of the same shape: the title remakes some
 * every step (the lamp flares' visibility mask, a copy of the screen), and making a stand-in for each was two
 * GPU allocations a step during play. The texture they stood in for has waited its flips (dead_free), so
 * nothing in flight still names them. */
typedef struct { SDL_GPUTexture *tex; SDL_GPUTextureCreateInfo ci; } Spare;
static Spare s_spare[32];
static int s_spare_n;

static void spare_put(SDL_GPUTexture *t, const SDL_GPUTextureCreateInfo *ci)
{
    if (!t) return;
    if (!ci || s_spare_n == (int)SDL_arraysize(s_spare)) { dead_push(t, 0); return; }
    s_spare[s_spare_n].tex = t;
    s_spare[s_spare_n++].ci = *ci;
}

static SDL_GPUTexture *spare_take(const SDL_GPUTextureCreateInfo *ci)
{
    int i;
    for (i = 0; i < s_spare_n; i++)
        if (!memcmp(&s_spare[i].ci, ci, sizeof *ci)) {
            SDL_GPUTexture *t = s_spare[i].tex;
            s_spare[i] = s_spare[--s_spare_n];
            return t;
        }
    return NULL;
}

static void scratch_drop(SDL_GPUTexture *real)
{
    int i;
    for (i = 0; i < s_scratch_n; i++)
        if (s_scratch[i].real == real) {
            const TexDesc *d = texdesc_find(real);
            int k;
            spare_put(s_scratch[i].tex, d ? &d->ci : NULL);
            for (k = 0; k < REC_N; k++) spare_put(s_scratch[i].snap[k], d ? &d->ci : NULL);
            s_scratch[i] = s_scratch[--s_scratch_n];
            return;
        }
}

static int is_depth(const TexDesc *d)
{
    return (d->ci.usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) != 0;
}

static Scratch *scratch_find(const SDL_GPUTexture *real)
{
    int i;
    for (i = 0; i < s_scratch_n; i++)
        if (s_scratch[i].real == real) return &s_scratch[i];
    return NULL;
}

static Scratch *scratch_get(SDL_GPUTexture *real)
{
    const TexDesc *d;
    Scratch *sc = scratch_find(real);
    if (sc) return sc;
    if (s_scratch_n == (int)SDL_arraysize(s_scratch) || !(d = texdesc_find(real))) return NULL;
    sc = &s_scratch[s_scratch_n];
    memset(sc, 0, sizeof *sc);
    sc->ci = d->ci;
    if ((sc->tex = spare_take(&d->ci)) != NULL) {
        int k;
        for (k = 0; k < REC_N; k++) sc->snap[k] = spare_take(&d->ci);
        sc->real = real;
        s_scratch_n++;
        return sc;
    }
    sc->tex = SDL_CreateGPUTexture(s_dev, &d->ci);
    if (getenv("RECOMP_INTERP_TRACE")) {
        char what[96];
        snprintf(what, sizeof what, "stand-in %ux%u levels %u format %d", d->ci.width, d->ci.height, d->ci.num_levels,
                 (int)d->ci.format);
        INTERP_ALLOC(what);
    }
    if (!sc->tex) { fail("interpolation target"); return NULL; }
    sc->real = real;
    s_scratch_n++;
    return sc;
}

/* A guest render target's stand-in and snapshots, made ahead of the first frame kept that draws into it, one
 * texture a flip and only while the title has time to spare (interp_prewarm_step). Made by that frame's flip
 * (several targets of a new scene at once) or as the title made its targets (a race's first frames), they held
 * the title's first catch-up steps after a load to 60-90 ms instead of 28: the clock dropped more and a race
 * start played out differently from the mod off. No frame is kept while some are still to make. */
static SDL_GPUTexture *s_prewarm[64];

static void interp_prewarm(SDL_GPUTexture *t)
{
    if (t && SDL_GetAtomicInt(&s_interp_on) && s_prewarm_n < (int)SDL_arraysize(s_prewarm))
        s_prewarm[s_prewarm_n++] = t;
}

/* One texture, if there is one to make and time for it; 1 while some are still to make. */
static int interp_prewarm_step(int calm)
{
    while (s_prewarm_n) {
        SDL_GPUTexture *t = s_prewarm[0];
        const TexDesc *d = texdesc_find(t);
        Scratch *sc;
        int k;
        if (!d || s_scratch_n >= (int)SDL_arraysize(s_scratch) - 16 || !(sc = scratch_get(t))) {
            memmove(s_prewarm, s_prewarm + 1, --s_prewarm_n * sizeof *s_prewarm);     /* gone, or no room */
            continue;
        }
        for (k = 0; k < REC_N && sc->snap[k]; k++) ;
        if (k == REC_N) { memmove(s_prewarm, s_prewarm + 1, --s_prewarm_n * sizeof *s_prewarm); continue; }
        if (calm && !(sc->snap[k] = SDL_CreateGPUTexture(s_dev, &d->ci)))
            memmove(s_prewarm, s_prewarm + 1, --s_prewarm_n * sizeof *s_prewarm);
        return 1;
    }
    return 0;
}

/* What a replayed pass reads for `real`: this replay's version if it drew one, else the snapshot. */
static SDL_GPUTexture *scratch_view(SDL_GPUTexture *real)
{
    int i;
    for (i = 0; i < s_scratch_n; i++)
        if (s_scratch[i].real == real)
            return s_scratch[i].written == s_replay ? s_scratch[i].tex :
                   s_scratch[i].snap[s_view_slot] ? s_scratch[i].snap[s_view_slot] : real;
    return real;
}

static void copy_levels(SDL_GPUCopyPass *cp, SDL_GPUTexture *from, SDL_GPUTexture *to, const SDL_GPUTextureCreateInfo *ci)
{
    uint32_t l, f, faces = ci->type == SDL_GPU_TEXTURETYPE_CUBE ? 6 : 1;
    for (l = 0; l < ci->num_levels; l++)
        for (f = 0; f < faces; f++) {
            SDL_GPUTextureLocation a, b;
            uint32_t w = ci->width >> l, h = ci->height >> l;
            memset(&a, 0, sizeof a);
            memset(&b, 0, sizeof b);
            a.texture = from; a.mip_level = l; a.layer = f;
            b.texture = to; b.mip_level = l; b.layer = f;
            SDL_CopyGPUTextureToTexture(cp, &a, &b, w ? w : 1, h ? h : 1, 1, false);
        }
}

/* A stand-in about to be drawn over without a clear starts as the frame left the title's target. */
static void scratch_seed(SDL_GPUCommandBuffer *c, Scratch *sc)
{
    SDL_GPUCopyPass *cp;
    if (!sc->snap[s_view_slot]) return;
    cp = SDL_BeginGPUCopyPass(c);
    copy_levels(cp, sc->snap[s_view_slot], sc->tex, &sc->ci);
    SDL_EndGPUCopyPass(cp);
}

static int snap_one(SDL_GPUCopyPass *cp, SDL_GPUTexture *real, int slot)
{
    const TexDesc *d;
    Scratch *sc;
    if (!real || !(d = texdesc_find(real)) || !(d->ci.usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
        return 1;                   /* not a render target: the title does not draw into it */
    if (!(sc = scratch_get(real))) return 0;
    if (sc->written == 0xFFFFFFFFu) return 1;
    if (!sc->snap[slot]) {
        if (!(sc->snap[slot] = SDL_CreateGPUTexture(s_dev, &d->ci))) {
            fail("interpolation snapshot");
            return 0;
        }
        INTERP_ALLOC("snapshot");
    }
    copy_levels(cp, real, sc->snap[slot], &sc->ci);
    sc->written = 0xFFFFFFFFu;      /* this flip's snapshot is taken */
    return 1;
}

/* At a flip, after the title's frame: every render target the frame draws into or reads, as it is now. */
static void rec_snapshot(Rec *r, int slot)
{
    SDL_GPUCopyPass *cp;
    size_t n, i;
    int ok = 1;
    SDL_GPUTexture *seen[256] = { 0 };      /* by address: the same few hundred are bound again and again */
    copy_end();
    if (!cmd() || !(cp = SDL_BeginGPUCopyPass(s_cmd))) { r->bad = 1; return; }
    for (i = 0; i < (size_t)s_scratch_n; i++) s_scratch[i].written = 0;
    for (n = 0; n < r->nitems && ok; n++) {
        const RecItem *it = &r->items[n];
        /* What the replays draw into is made here: they may run on the image thread, which makes no textures. */
        if (it->kind == R_PASS && it->depth) ok &= scratch_get(it->depth) != NULL;
        if (it->kind == R_COPY || it->kind == R_MIP_BLIT) ok &= scratch_get(it->color) != NULL;
        ok &= snap_one(cp, it->kind == R_HOST ? (SDL_GPUTexture *)it->ht.colour : it->color, slot);
        if (it->kind == R_COPY || it->kind == R_MIP_BLIT) ok &= snap_one(cp, it->depth, slot);
        if (it->kind != R_PASS) continue;
        for (i = 0; i < it->nops && ok; i++) {
            const Op *o = &r->ops[it->op0 + i];
            if (o->kind == OP_SAMPLERS) {
                const SDL_GPUTextureSamplerBinding *b = (const SDL_GPUTextureSamplerBinding *)(r->arena + o->a);
                uint32_t q;
                for (q = 0; q < o->b && ok; q++) {
                    SDL_GPUTexture **s = &seen[((uintptr_t)b[q].texture >> 4 ^ (uintptr_t)b[q].texture >> 12) & 255];
                    if (*s != b[q].texture) ok &= snap_one(cp, *s = b[q].texture, slot);
                }
            }
        }
    }
    /* The flipped surface too: the window is shown its snapshot. */
    if (ok) ok &= snap_one(cp, r->final.tex, slot);
    SDL_EndGPUCopyPass(cp);
    for (i = 0; i < (size_t)s_scratch_n; i++) s_scratch[i].written = 0;
    if (!ok) r->bad = 1;
}

/* The kept frame again, its paired constants at t between the frame before (0) and itself (1). */
#define REPLAY_FAIL(what) do { static unsigned n_; if (n_++ < 3) { \
    fprintf(stderr, "[INTERP] replay stopped: %s (%s, %u textures known, %d stand-ins)\n", what, SDL_GetError(), \
            (unsigned)s_texdesc_n, s_scratch_n); fflush(stderr); } } while (0)
static int rec_replay(Rec *r, float t)
{
    static float mix[CSET_FLOATS];
    static UbConsts where;
    SDL_GPUCommandBuffer *c = cmd();
    size_t n, i, k = 0, placed = 0, shade = 0;
    uint32_t ps = 0;            /* a draw's own pixel constants, while others are pushed (shades_was) */
    if (!c) { REPLAY_FAIL("cmd"); return 0; }
    if (!rec_vblend(r, t, c)) { REPLAY_FAIL("vertex blend"); return 0; }
    s_replay++;
    for (n = 0; n < r->nitems; n++) {
        RecItem *it = &r->items[n];
        if (it->unseen) continue;
        if (it->kind == R_COPY) {
            Scratch *d = scratch_find(it->color);
            SDL_GPUTextureLocation a, b;
            SDL_GPUCopyPass *cp;
            if (!d) { REPLAY_FAIL("copy-dst"); return 0; }
            if (!it->part.w) continue;          /* it holds that already */
            if (d->written != s_replay) {
                if (d->ci.num_levels > 1 || it->w != d->ci.width || it->h != d->ci.height) scratch_seed(c, d);
                d->written = s_replay;
            }
            memset(&a, 0, sizeof a);
            memset(&b, 0, sizeof b);
            a.texture = scratch_view(it->depth); a.mip_level = it->b;
            b.texture = d->tex; b.mip_level = it->a;
            a.x = b.x = (uint32_t)it->part.x; a.y = b.y = (uint32_t)it->part.y;
            cp = SDL_BeginGPUCopyPass(c);
            SDL_CopyGPUTextureToTexture(cp, &a, &b, (uint32_t)it->part.w, (uint32_t)it->part.h, 1, false);
            SDL_EndGPUCopyPass(cp);
        } else if (it->kind == R_MIP_BLIT) {
            Scratch *d = scratch_find(it->color);
            SDL_GPUBlitInfo blit = {0};
            if (!d) { REPLAY_FAIL("mip-blit-dst"); return 0; }
            if (d->written != s_replay) { scratch_seed(c, d); d->written = s_replay; }
            blit.source = (SDL_GPUBlitRegion){scratch_view(it->depth), it->b, 0, 0, 0,
                                              it->source_w, it->source_h};
            blit.destination = (SDL_GPUBlitRegion){d->tex, it->a, 0, 0, 0, it->w, it->h};
            blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
            blit.filter = SDL_GPU_FILTER_LINEAR;
            SDL_BlitGPUTexture(c, &blit);
        } else if (it->kind == R_MIPS) {
            Scratch *m = scratch_find(it->color);
            if (m && m->written == s_replay) SDL_GenerateMipmapsForGPUTexture(c, m->tex);
        } else if (it->kind == R_HOST) {
            Scratch *col = scratch_find((SDL_GPUTexture *)it->ht.colour);
            NvHostTarget ht = it->ht;
            if (!col) { REPLAY_FAIL("host-dst"); return 0; }
            if (col->written != s_replay) { scratch_seed(c, col); col->written = s_replay; }
            ht.context = c;
            ht.colour = col->tex;
            ht.depth = scratch_view((SDL_GPUTexture *)it->ht.depth);
            it->draw(&ht, r->arena + it->user);
        } else {
            Scratch *sc = it->color ? scratch_find(it->color) : NULL;
            Scratch *sd = it->depth ? scratch_find(it->depth) : NULL;
            SDL_GPUColorTargetInfo ct;
            SDL_GPUDepthStencilTargetInfo dt;
            SDL_GPURenderPass *rp;
            SDL_GPUGraphicsPipeline *pipe = NULL;
            SDL_GPUViewport vp;
            SDL_Rect scs;
            SDL_FColor blend;
            int vp_set = 0, sc_set = 0, blend_set = 0, ref_set = -1, ub = 0;
            int cclear = it->color_clear, dclear = it->depth_clear;
            SDL_GPUTextureSamplerBinding seen[16], bound[16];   /* as kept, and what that is in this replay */
            uint32_t nseen = 0;
            if ((it->color && !sc) || (it->depth && !sd)) { REPLAY_FAIL("pass-target"); return 0; }
            if (sc && sc->written != s_replay) {
                if (!cclear) scratch_seed(c, sc);
                sc->written = s_replay;
            }
            /* Depth is not copied: a frame's first pass on a depth buffer clears it. */
            if (sd && sd->written != s_replay) { dclear = 1; sd->written = s_replay; }
            memset(&ct, 0, sizeof ct);
            memset(&dt, 0, sizeof dt);
            ct.texture = sc ? sc->tex : NULL;
            ct.load_op = cclear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
            ct.clear_color = it->clear_color;
            ct.store_op = SDL_GPU_STOREOP_STORE;
            dt.texture = sd ? sd->tex : NULL;
            dt.load_op = dt.stencil_load_op = dclear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
            dt.store_op = dt.stencil_store_op = SDL_GPU_STOREOP_STORE;
            dt.clear_depth = 1.0f;
            rp = SDL_BeginGPURenderPass(c, sc ? &ct : NULL, sc ? 1 : 0, sd ? &dt : NULL);
            if (!rp) { REPLAY_FAIL("render-pass"); return 0; }
            for (i = 0; i < it->nops; i++) {
                const Op *o = &r->ops[it->op0 + i];
                switch (o->kind) {
                case OP_PIPE:
                    if (o->pipe != pipe) { SDL_BindGPUGraphicsPipeline(rp, o->pipe); pipe = o->pipe; }
                    if (o->a && !ub) {      /* nothing else in a pass binds buffers */
                        SDL_GPUBufferBinding ib = { r->ibuf, 0 };
                        ub = 1;
                        SDL_BindGPUVertexStorageBuffers(rp, 0, &r->vbuf, 1);
                        SDL_BindGPUIndexBuffer(rp, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                    }
                    break;
                case OP_VUNI: {
                    const void *data = r->arena + o->a;
                    while (k < r->nsets && r->sets[k].op < it->op0 + i) k++;
                    if (k < r->nsets && r->sets[k].op == it->op0 + i && r->sets[k].lerp) {
                        const float *cur = (const float *)data, *from = r->adj + r->sets[k].adj;
                        int e;
                        for (e = 0; e < CSET_FLOATS; e++)   /* equal (infinite ones too) stay as they are */
                            mix[e] = from[e] == cur[e] ? cur[e] : from[e] + (cur[e] - from[e]) * t;
                        for (e = 0; e < CAMERA_ROWS; e++) mix[4 * (FLARE_CAMERA + e) + 3] += r->sets[k].bend[e] * t * (1.0f - t);
                        data = mix;
                    }
                    while (placed < r->nplaced && r->placed[placed].ubc < o->a) placed++;
                    if (o->slot == 0 && placed < r->nplaced && r->placed[placed].ubc == o->a) {
                        const Placed *w = &r->placed[placed];
                        float *d = where.def[w->row];
                        int e;
                        memcpy(&where, data, sizeof where);
                        for (e = 0; e < 12; e++) d[e] = w->was[e] + (d[e] - w->was[e]) * t;
                        data = &where;
                    }
                    SDL_PushGPUVertexUniformData(c, o->slot, data, o->b);
                    break;
                }
                case OP_FUNI:
                    if (o->slot == 1) ps = 0;
                    SDL_PushGPUFragmentUniformData(c, o->slot, r->arena + o->a, o->b);
                    break;
                case OP_SAMPLERS: {
                    const SDL_GPUTextureSamplerBinding *b = (const SDL_GPUTextureSamplerBinding *)(r->arena + o->a);
                    uint32_t q, nb = o->b < 16 ? o->b : 16;
                    for (q = 0; q < nb; q++) {      /* most stay as the draw before had them: no search */
                        if (q >= nseen || seen[q].texture != b[q].texture) bound[q].texture = scratch_view(b[q].texture);
                        bound[q].sampler = b[q].sampler;
                        seen[q] = b[q];
                    }
                    if (nb > nseen) nseen = nb;
                    SDL_BindGPUFragmentSamplers(rp, 0, bound, nb);
                    break;
                }
                case OP_DRAWI:
                case OP_DRAW:
                    if (o->sc.w <= 0 || o->sc.h <= 0) break;   /* writes nothing, as in flush_batch */
                    while (shade < r->nshades && r->shades[shade].op < it->op0 + i) shade++;
                    if (shade < r->nshades && r->shades[shade].op == it->op0 + i) {
                        const Shade *w = &r->shades[shade];
                        PSConsts mixed = *(const PSConsts *)(r->arena + (ps = w->ps));
                        shade_blend(&mixed, &w->was, t);
                        SDL_PushGPUFragmentUniformData(c, 1, &mixed, sizeof mixed);
                    } else if (ps) {
                        SDL_PushGPUFragmentUniformData(c, 1, r->arena + ps, sizeof(PSConsts));
                        ps = 0;
                    }
                    if (!vp_set || memcmp(&vp, &o->vp, sizeof vp)) { vp = o->vp; vp_set = 1; SDL_SetGPUViewport(rp, &vp); }
                    if (!sc_set || memcmp(&scs, &o->sc, sizeof scs)) { scs = o->sc; sc_set = 1; SDL_SetGPUScissor(rp, &scs); }
                    if (!blend_set || memcmp(&blend, &o->blend, sizeof blend)) {
                        blend = o->blend; blend_set = 1;
                        SDL_SetGPUBlendConstants(rp, blend);
                    }
                    if (ref_set != o->stencil_ref) { ref_set = o->stencil_ref; SDL_SetGPUStencilReference(rp, o->stencil_ref); }
                    if (o->kind == OP_DRAWI) SDL_DrawGPUIndexedPrimitives(rp, o->a, 1, o->b, 0, 0);
                    else SDL_DrawGPUPrimitives(rp, o->a, 1, o->b, 0);
                    break;
                }
            }
            SDL_EndGPURenderPass(rp);
        }
    }
    return 1;
}

/* RECOMP_INTERP_TRACE: once a second, what the interpolation is doing. */
static void interp_trace(const Rec *r, float t, int64_t cost, int shown)
{
    static int on = -1;
    static int64_t last, sum;
    static unsigned frames, fallbacks;
    int64_t now;
    if (on < 0) on = getenv("RECOMP_INTERP_TRACE") != NULL;
    if (!on) return;
    now = qpc();
    if (shown) { frames++; sum += cost; } else fallbacks++;
    if (!last) last = now;
    if (now - last < qpf()) return;
    {   /* What the stand-ins and snapshots hold, roughly (largest formats used here: 8 bytes a texel). */
        double mb = 0;
        int i, k;
        for (i = 0; i < s_scratch_n; i++) {
            const SDL_GPUTextureCreateInfo *ci = &s_scratch[i].ci;
            double one = (double)ci->width * ci->height * ci->layer_count_or_depth *
                  (ci->format == SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM ? 8 : 4) * 1.34 / 1048576.0;
            mb += one;
            for (k = 0; k < REC_N; k++) if (s_scratch[i].snap[k]) mb += one;
        }
        fprintf(stderr, "[INTERP] stand-ins and snapshots about %.0f MB; draws with blended vertices %u of %u | room %d "
                "| %d of %d steps late\n", mb, r ? r->stat_vblend : 0, r ? (unsigned)r->nvd : 0, s_interp_room, s_win_late,
                s_win_flips);
    }
    fprintf(stderr, "[INTERP] %u frames (%u repeats) %.2f ms each | sets %u paired %u moving %u | items %u targets %d | "
            "vertex %.1f MB index %.1f MB | t %.2f | why %u %u %u %u %u %u bad %u nosurf %u flips %u\n",
            frames, fallbacks, frames ? sum * 1000.0 / (double)qpf() / frames : 0.0,
            r ? (unsigned)r->nsets : 0, r ? r->stat_paired : 0, r ? r->stat_lerp : 0,
            r ? (unsigned)r->nitems : 0, s_scratch_n,
            r ? r->vpos / 1048576.0 : 0.0, r ? r->ipos / 1048576.0 : 0.0, t,
            s_why[0], s_why[1], s_why[2], s_why[3], s_why[4], s_why[5], s_why[6], s_why[7], s_flips);
    memset(s_why, 0, sizeof s_why);
    fflush(stderr);
    last = now;
    sum = 0;
    frames = fallbacks = 0;
}

/* The frame for this moment, to the window; 0 when there is none to show (the caller repeats the last image
 * instead). The display runs a step plus the usual flip delay behind the newest step, so the frames on both
 * sides of the moment it shows have flipped: a pair (the frame before and the frame) is shown at t of the
 * way between their steps. */

/* Frames in between may only use time the title does not: game behaviour must not change with the mod (the step
 * clock catches up for 133 ms and then drops time, and input is read at each step's start). s_flip_avg, how long
 * after its step began the title's frame flips, is measured with frames in between being made, so it already holds
 * what they take from it: they are made until it nears the whole step and steps begin late for it. (Reserving a quarter of the step and twice
 * each frame's cost on top left one frame a step at any frame limit: 35 images a second at 120 FPS, fewer than
 * with the mod off.) 1: a frame may be made; 0: over budget, none made this step; -1: behind;
 * -2: over budget after some. */
static int interp_budget(int64_t now)
{
    static int64_t step_of, last;
    static int used;
    int64_t tick, step;
    SDL_LockSpinlock(&s_tick_lock);
    tick = s_tick_qpc;
    step = s_step_qpc;
    SDL_UnlockSpinlock(&s_tick_lock);
    if (!step) return 1;                    /* no step clock (menus): nothing to keep pace with */
    /* Behind: the next step is due already (catching up after a load). Few images are made then, as the title needs
     * the time: at the full rate its catch-up steps took 45 ms instead of 16 at a race start, and the clock dropped
     * more time. With none at all, one slow step stopped the picture for the 50 to 100 ms the title took to catch up. */
    if (now >= tick + step_slack(step)) {
        if (now - last < qpf() / 64) return 0;
        last = now;
        return 1;
    }
    if (tick != step_of) { step_of = tick; used = 0; }
    /* Over budget after frames in between this step: the last one stays up. Presenting the pair's end frame
     * here moved the shown moment to the pair's end, and at a high frame cap (the budget spent every step) every
     * later frame was held at t = 1: about 30 images a second at 240 FPS. One every half step all the same: none at
     * all until the next step stopped the picture for 30 ms at a time in a crowded race. */
    if (used && s_flip_avg > step - step / 8 && s_late_avg > step / 4 &&
        now - last < step * 7 / 16) return 0;
    used = 1;
    last = now;
    return 1;
}

/* The moment an image shows, on an even beat. Images come out unevenly (13 ms after one, 20 after the next: the thread
 * that makes them is also drawing the title's step), but a display no faster than the frame limit shows them evenly.
 * Moved as far as the time that made them, the picture shook from side to side in every turn. The beat follows
 * `real`, and starts again from it after a gap. A faster display shows each when it comes: nothing to even out.
 * RECOMP_INTERP_REFRESH=<Hz> stands in for the display's (recordings are played at 60). */
static int64_t interp_beat(int64_t real)
{
    static int refresh;
    static int64_t beat, last;
    static int limit = -2;
    int64_t step, off, n;
    if (limit == -2) limit = recomp_frame_limit_from_env();
    if (!refresh) {
        const char *e = getenv("RECOMP_INTERP_REFRESH");
        if (!e || (refresh = atoi(e)) <= 0) refresh = recomp_display_refresh();
    }
    if (limit > 0 && refresh > limit + limit / 4) return real;
    step = interp_interval();
    if (limit <= 0 || step < qpf() * 4 / 5 / refresh) return real;      /* more images than it shows: the display takes the newest */
    if (step < qpf() / refresh) step = qpf() / refresh;
    n = last ? (real - last + step / 2) / step : 0;
    beat += n * step;
    off = real - beat;
    if (!last || off > step * 3 / 4 || off < -step * 3 / 4) beat = real;
    else beat += off / 8;
    last = real;
    return beat;
}

static int interp_present(FlipPacing *pacing)
{
    Rec *r;
    XboxOverlay ovl;
    Surface view;
    int64_t now = qpc(), moment, start;
    float t;
    int ok;
    /* Asking takes in the title's newest movie frame: for the drawing thread only. */
    if (s_show_thread ? SDL_GetAtomicInt(&s_movie) : xbox_FramebufferOverlay(&ovl)) { WHY(2); interp_trace(NULL, 0, 0, 0); return 0; }
    if (s_rec_act < 0) match_take(1);
    if (s_rec_act < 0 || !s_rec[s_rec_act].valid) { WHY(0); interp_trace(NULL, 0, 0, 0); return interp_holding(); }
    /* The pair being matched, when the image is past the one before it (it is nearly done). */
    match_take(s_rec_pend < 0 && now - s_rec[s_rec_act].period - s_flip_lat - qpf() / 1000 > s_rec[s_rec_act].t_frame);
    r = &s_rec[s_rec_pend >= 0 ? s_rec_pend : s_rec_act];
    moment = interp_beat(now - r->period - s_flip_lat - qpf() / 1000);
    if (moment < s_moment) moment = s_moment;
    /* The next pair once the moment reaches its first frame. */
    if (s_rec_pend >= 0 && moment >= s_rec[s_rec_pend].t_frame - s_rec[s_rec_pend].period) {
        s_rec_act = s_rec_pend;
        s_rec_pend = -1;
    }
    r = &s_rec[s_rec_act];
    start = r->t_frame - r->period;
    if (moment - r->t_frame > 4 * r->period) { WHY(3); interp_trace(r, 0, 0, 0); return 0; }
    if (moment > r->t_frame) {                             /* the next frame is late: hold, and leave the */
        moment = r->t_frame;                               /* title more of the GPU */
        if (s_interp_room < 64) s_interp_room++;
    }
    if (moment < start) moment = start;
    s_moment = moment;
    t = (float)((double)(moment - start) / (double)r->period);
    s_view_slot = s_rec_act;
    {   /* RECOMP_INTERP_SELFCHECK (diagnostic): per pair, its real last frame, then the pair replayed at t=0, then
         * nothing. Replayed at 0, a pair must look like the pair before's last frame ([REC] t 1.0 then 0.0): any
         * difference is a wrong pairing or jump. Ignores the budget; for recordings only. */
        static int check = -1;
        static int64_t shown_end, shown_zero;
        if (check < 0) check = getenv("RECOMP_INTERP_SELFCHECK") != NULL;
        if (check) {
            if (shown_end != r->t_frame) {
                shown_end = r->t_frame;
                s_replay++;
                view = r->final;
                view.tex = scratch_view(r->final.tex);
                s_rec_kind = 1; s_rec_t = 1.0f; s_rec_moment = r->t_frame;
                if (!keep_surface(&view) || !present_kept_image(pacing)) return 0;
                return 1;
            }
            if (shown_zero == r->t_frame) return 1;
            shown_zero = r->t_frame;
            fprintf(stderr, "[SC] %.3f sets %zu paired %u lerp %u cut %d | vdraws %zu nopartner %u same %u jumped %u "
                    "bytes %u incoherent %u blended %u placed %zu\n", r->t_frame * 1000.0 / (double)qpf(), r->nsets, r->stat_paired,
                    r->stat_lerp, r->cut, r->nvd, r->vwhy[0], r->vwhy[1], r->vwhy[2], r->vwhy[3], r->vwhy[4], r->stat_vblend, r->nplaced);
            t = 0.0f;
            moment = r->t_frame;
            goto replay;
        }
    }
    /* Behind, or over this step's budget with a frame in between up already: that one stays. Not the scanout: it is
     * the title's newest frame, ahead of the pair, and the next frame in between would go back. */
    if (!interp_budget(now)) { WHY(1); return 1; }
    {   /* RECOMP_INTERP_FORCET=0|1 (diagnostic): every frame at one end of its pair. At 0 it must look like the
         * frame before, at 1 like the newest; anything else is a wrong pairing. */
        static float ft = -2;
        if (ft == -2) { const char *e = getenv("RECOMP_INTERP_FORCET"); ft = e ? (float)atof(e) : -1; }
        if (ft >= 0) t = ft;
    }
replay:
    /* Nothing moving: the frame as the title left it (its snapshot, not the stand-ins of the last replay). */
    if (!r->stat_lerp && !r->stat_vblend && !r->nplaced) s_replay++;
    else if (!rec_replay(r, t)) { WHY(4); rec_invalidate(); interp_trace(r, t, 0, 0); return 0; }
    view = r->final;
    view.tex = scratch_view(r->final.tex);
    s_rec_kind = 1; s_rec_t = t; s_rec_moment = moment;
    if (!keep_surface(&view) || !present_kept_image(pacing)) { WHY(5); interp_trace(r, t, 0, 0); return 0; }
    s_interp_shown = qpc();
    interp_trace(r, t, s_interp_shown - now, 1);
    {   /* A running average: interp_interval keeps to it. One that hung (1.6 s, the computer busy) counts as a step: at its
         * own length none was ever due again, and the average stayed. */
        int64_t cost = qpc() - now;
        s_interp_cost += ((cost < r->period ? cost : r->period) - s_interp_cost) / 8;
    }
    {   /* RECOMP_INTERP_TRACE=2: each frame's present time and the moment it shows, both in ms. Evenly
         * spaced moments that never go back are smooth motion; a repeated moment is a hold (late frame). */
        static int each = -1;
        if (each < 0) each = getenv("RECOMP_INTERP_TRACE") && atoi(getenv("RECOMP_INTERP_TRACE")) >= 2;
        if (each)
            fprintf(stderr, "[INTERP_T] %.3f %.3f %d %d %.3f\n", now * 1000.0 / (double)qpf(), moment * 1000.0 / (double)qpf(),
                    0, s_rec_act, t);
    }
    return 1;
}

static SDL_AtomicInt s_manual_present;
void nv2a_d3d_manual_present(int enabled)
{
    SDL_SetAtomicInt(&s_manual_present, enabled != 0);
}

static void show_start(void);

static void flip_present(uint32_t surface_addr, uint32_t pitch, int show)
{
    Surface *s;
    FlipPacing pacing = { 0, 0 };
    show = show && !SDL_GetAtomicInt(&s_manual_present);
    fbw_sdl_pump();
    if (s_overlay.frame) s_overlay.frame();
    s = surface_find(phys(surface_addr));
    if (!s && pitch)
        s = scan_surface(surface_addr, pitch);
    s_shown = s;
    rec_end(s);
    rec_outside_begin();
    s_flips++;
    dead_collect();
    {   /* RECOMP_RT_PROBE=x,y,w,h (guest pixels): the frame's RGBA there, as the flipped surface holds it. */
        static const char *roi = (const char *)-1;
        unsigned px0, py0, pw, ph;
        if (roi == (const char *)-1) roi = getenv("RECOMP_RT_PROBE");
        {   /* RECOMP_RT_DUMP=<file>: while <file>.req exists, write the flipped surface as raw w,h + BGRA to <file>. */
            static const char *dump = (const char *)-1;
            char req[512];
            if (dump == (const char *)-1) dump = getenv("RECOMP_RT_DUMP");
            if (dump && s && snprintf(req, sizeof req, "%s.req", dump) > 0) {
                FILE *rq = fopen(req, "rb");
                if (rq) {
                    uint32_t *all = (uint32_t *)malloc((size_t)s->w * s->h * 4);
                    fclose(rq);
                    if (all && nv2a_d3d_surface_read(s->phys, 0, 0, s->w, s->h, all)) {
                        FILE *o = fopen(dump, "wb");
                        if (o) {
                            uint32_t hdr[2] = { s->w, s->h };
                            fwrite(hdr, 4, 2, o);
                            fwrite(all, 4, (size_t)s->w * s->h, o);
                            fclose(o);
                            remove(req);
                        }
                    }
                    free(all);
                }
            }
        }
        if (roi && s && sscanf(roi, "%u,%u,%u,%u", &px0, &py0, &pw, &ph) == 4 && pw && ph && pw * ph <= 4096) {
            static uint32_t px[4096];
            if (nv2a_d3d_surface_read(s->phys, px0, py0, pw, ph, px)) {
                double sum[4] = {0, 0, 0, 0};
                unsigned amax = 0, rmax = 0, i;
                for (i = 0; i < pw * ph; i++) {
                    unsigned b = px[i] & 255, g = (px[i] >> 8) & 255, r = (px[i] >> 16) & 255, a = px[i] >> 24;
                    sum[0] += r; sum[1] += g; sum[2] += b; sum[3] += a;
                    if (a > amax) amax = a;
                    if (r > rmax) rmax = r;
                }
                fprintf(stderr, "[PROBE] rgba mean %.0f %.0f %.0f %.0f max a %u r %u\n", sum[0] / (pw * ph), sum[1] / (pw * ph),
                        sum[2] / (pw * ph), sum[3] / (pw * ph), amax, rmax);
                fflush(stderr);
            }
        }
    }
    s_last_flip = SDL_GetTicks();
    if (s_overlay.idle_present) s_overlay.idle_present((uint32_t)s_last_flip, 0, 0);
    {
        int64_t t0 = s_prof_on > 0 ? qpc() : 0, t1;
        writeback_surfaces();
        t1 = s_prof_on > 0 ? qpc() : 0;
        if (show) present_surface(s, &pacing);
        else if (SDL_GetAtomicInt(&s_manual_present)) {
            int kept;
            s_keep_unshown = SDL_GetAtomicInt(&s_interp_on);
            kept = keep_surface(s);
            s_keep_unshown = 0;
            /* Freeze this completed frame before the guest reuses its target. */
            if (kept) { flush_batch(); submit(NULL); }
        }
        if (s_prof_on > 0) {
            s_prof[PROF_WRITEBACK] += t1 - t0;
            s_prof[PROF_PRESENT] += qpc() - t1 - pacing.ticks;
        }
    }
    if (show) {
        pace_flip(&pacing);
        frame_csv(pacing.ticks);
    }
    RECOMP_PROFILE_FRAME();
    prof_report();
    display_config(0);
    s_frame++;
    rec_outside_end();
    rec_begin();
}

void nv2a_d3d_flip_present(uint32_t surface_addr, uint32_t pitch, int show)
{
    if (!nv2a_d3d_init())
        return;
    show_start();
    show_lock();
    flip_present(surface_addr, pitch, show);
    if (s_show_lock) { copy_end(); submit(NULL); }      /* the snapshots, before an image reads them */
    show_unlock();
}

void nv2a_d3d_flip(uint32_t surface_addr, uint32_t pitch)
{
    nv2a_d3d_flip_present(surface_addr, pitch, 1);
}

/* The title's thread asks for a frame by raising a flag and waits for this thread to lower it; it
 * sleeps on a semaphore the presenter posts when it is done (see nv2a_d3d11.c: yielding in a loop kept
 * a core busy). A stale post only makes one wait return early, and the loop rechecks the flag; the short
 * timeout is a safety net. The semaphore is made by the title's thread before it raises its flag. */
static SDL_Semaphore *s_request_done;

static void request_raise(SDL_AtomicInt *flag)
{
    if (!s_request_done)
        s_request_done = SDL_CreateSemaphore(0);
    SDL_SetAtomicInt(flag, 1);
}

static void request_wait(SDL_AtomicInt *flag)
{
    while (SDL_GetAtomicInt(flag)) {
        if (s_request_done)
            SDL_WaitSemaphoreTimeout(s_request_done, 10);
        else
            SDL_Delay(0);
    }
}

static void request_complete(SDL_AtomicInt *flag)
{
    SDL_SetAtomicInt(flag, 0);
    if (s_request_done)
        SDL_SignalSemaphore(s_request_done);
}

/* The last flipped frame shown again, paced like a flip (see nv2a_d3d11.c). */
static SDL_AtomicInt s_repeat;

void nv2a_d3d_repeat_frame(void)
{
    if (!s_shown)
        return;
    request_raise(&s_repeat);
    request_wait(&s_repeat);
}

/* A frame between the title's last two (see "frame interpolation" above), shown like a repeated frame. The
 * renderer places it by the time since the last flip; t and need_new are not used. The first call turns the
 * keeping of frames on, and frames are repeated until two have been kept. */
static SDL_AtomicInt s_interp_req;

void nv2a_d3d_interp_frame(float t, int need_new)
{
    (void)t; (void)need_new;
    if (!s_shown)
        return;
    SDL_SetAtomicInt(&s_interp_on, 1);
    /* The renderer is making them by itself (interp_due). Asked for on the title's clock as well, one that came just
     * after another was dropped and the next was a whole frame away: 130 images a second at a limit of 180, the
     * drawing thread idle. */
    if (SDL_GetAtomicInt(&s_self_paced)) return;
    request_raise(&s_interp_req);
    request_wait(&s_interp_req);
}

/* Frames are made from snapshots, not from the targets the title is drawing into now, so the window gets them from
 * here at the usual rate whatever the title is doing. It asks for them only until the first, and when there are
 * none to make. */
static int64_t interp_interval(void)
{
    static int limit = -2;
    int64_t base;
    if (limit == -2) limit = recomp_frame_limit_from_env();
    base = qpf() / (limit > 0 ? limit : 1000);
    /* Never faster than the GPU makes them, with room left for the title's own frames (s_interp_room): asked
     * for at the frame limit regardless, heavy settings (4x scale, MSAA) queued frames behind each other,
     * starved the title's steps (20 a second, not 30) and showed them unevenly, with repeats. */
    if (limit <= 0 && s_show_lock && s_interp_room == 12) return 0;         /* the image thread's own time, nothing late */
    return s_interp_cost * s_interp_room / 8 > base ? s_interp_cost * s_interp_room / 8 : base;
}

static int64_t s_busy_retry;

static int interp_due(void)
{
    int64_t now;
    if (!SDL_GetAtomicInt(&s_interp_on) || !SDL_GetAtomicInt(&s_manual_present) || (s_rec_act < 0 && s_match < 0))
        return 0;
    now = qpc();
    return now >= s_busy_retry && now - s_last_present_qpc >= interp_interval();
}

/* A frame in between, if one is due; 1 if it was seen to. */
static int interp_show(void)
{
    FlipPacing pacing = { 1, 0 };
    int64_t before = s_last_present_qpc;
    int shown;
    if (!interp_due()) return 0;
    shown = interp_present(&pacing);
    SDL_SetAtomicInt(&s_self_paced, shown);
    /* Handled without presenting (over budget, or the title behind), or none to make (a movie is showing, the frames
     * are stale: what the window shows comes from the drawing thread): the next try waits a frame too, at
     * least 1 ms, or 4 when nothing could be shown (a minimised window). Retried at once, the drawing thread asked tens of thousands of times a second, and the title's catch-up steps after a load took
     * 90 ms instead of 27. */
    if (!shown || s_last_present_qpc == before) {
        int64_t wait = interp_interval(), least = qpf() / (shown ? 1000 : 250);
        s_busy_retry = qpc() + (wait > least ? wait : least);
    }
    return shown;
}

static int SDLCALL show_run(void *unused)
{
    (void)unused;
    s_show_thread = 1;
    s_rec_pause = 1;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    for (;;) {
        int64_t now = qpc(), wait = qpf() / 1000, give = now + qpf() / 5000;
        while (SDL_GetAtomicInt(&s_show_want) && qpc() < give) SDL_CPUPauseInstruction();
        SDL_LockMutex(s_show_lock);
        if (!SDL_GetAtomicInt(&s_host_ui)) interp_show();
        if (s_rec_act >= 0 || s_match >= 0) {
            int64_t due = s_last_present_qpc + interp_interval();
            now = qpc();
            if (s_busy_retry > due) due = s_busy_retry;
            wait = due - now;
        }
        SDL_UnlockMutex(s_show_lock);
        if (wait > 0) SDL_DelayPrecise((Uint64)((double)wait * 1e9 / (double)qpf()));
    }
    return 0;
}

/* At a flip: the image thread, once there are frames to keep. RECOMP_INTERP_THREAD=0: the drawing thread makes the
 * images, as it does while host UI (the debug overlay) is open over them. */
static void show_start(void)
{
    static int tried;
    const char *e;
    SDL_Thread *th;
    if (tried || !s_window || !SDL_GetAtomicInt(&s_interp_on) || !SDL_GetAtomicInt(&s_manual_present)) return;
    tried = 1;
    e = getenv("RECOMP_INTERP_THREAD");
    if ((e && !atoi(e)) || !(s_show_lock = SDL_CreateMutex())) return;
    if ((th = SDL_CreateThread(show_run, "images", NULL)) != NULL) { SDL_DetachThread(th); return; }
    SDL_DestroyMutex(s_show_lock);
    s_show_lock = NULL;
}

static void tick_locked(void);

void nv2a_d3d_tick(void)
{
    static int64_t next_poll;
    int64_t now;
    if (s_init_state <= 0 && !nv2a_d3d_init())
        return;
    if (!s_show_lock) { tick_locked(); return; }
    /* The caller spins on this: without anything to do, no lock. */
    if (SDL_GetAtomicInt(&s_interp_req) || SDL_GetAtomicInt(&s_repeat)) show_lock();
    else {
        now = qpc();
        if (now < next_poll) return;
        if (!SDL_TryLockMutex(s_show_lock)) { SDL_SetAtomicInt(&s_show_want, 1); return; }
        SDL_SetAtomicInt(&s_show_want, 0);
        next_poll = now + qpf() / 1000;
    }
    tick_locked();
    show_unlock();
}

static void tick_locked(void)
{
    uint64_t now;
    uint32_t va, pitch;
    int interp, polled;
    static int64_t next_poll;
    /* The caller spins on this between the title's submissions, and the title waits for the caller: window
     * events and the scanout below are looked at once a millisecond, not on every pass. */
    polled = qpc() >= next_poll;
    if (polled) {
        next_poll = qpc() + qpf() / 1000;
        fbw_sdl_pump();
    }
    interp = SDL_GetAtomicInt(&s_interp_req);
    if (interp || SDL_GetAtomicInt(&s_repeat)) {
        FlipPacing pacing = { SDL_GetAtomicInt(&s_manual_present) != 0, 0 };
        rec_outside_begin();
        /* One may have just gone out: keep to the frame rate. */
        int too_soon = interp && s_rec_act >= 0 && qpc() - s_last_present_qpc < interp_interval() * 3 / 4;
        if (!too_soon && !(interp && interp_present(&pacing))) {
            if (interp) s_moment = s_flip_moment;       /* the newest frame: those in between go on from it */
            /* s_shown only while no frame has been kept: it may be half drawn by now. A window that takes no
             * image (hidden, minimised) is not a reason to replace the kept one with it. */
            if (!present_kept_image(&pacing) && !s_kept) present_surface(s_shown, &pacing);
        }
        pace_flip(&pacing);
        frame_csv(pacing.ticks);
        s_frame++;
        rec_outside_end();
        if (interp) request_complete(&s_interp_req);
        else request_complete(&s_repeat);
        return;
    }
    if (polled && s_show_lock) SDL_SetAtomicInt(&s_host_ui, xbox_FramebufferHostInputCaptured());
    if ((!s_show_lock || SDL_GetAtomicInt(&s_host_ui)) && interp_due()) {
        int shown;
        rec_outside_begin();
        shown = interp_show();
        rec_outside_end();
        if (shown) return;
    }
    if (!polled) return;
    XboxOverlay ovl;
    int movie = xbox_FramebufferOverlay(&ovl);
    SDL_SetAtomicInt(&s_movie, movie);
    now = SDL_GetTicks();
    if (now - s_last_present < 16)
        return;
    /* Frame interpolation shows the title's frames, a step behind: showing what is scanned out now would put
     * the newest frame between them. Loading screens, which do not flip, still get here. */
    if (SDL_GetAtomicInt(&s_interp_on) && (s_rec_act >= 0 || interp_holding()) && now - s_last_flip < 250)
        return;
    /* A title that asks for its frames (manual present) gets the one kept at its last flip. The surface scanned
     * out is the one it is drawing the next frame into: shown here, the HUD, glass and trees flickered. */
    if (SDL_GetAtomicInt(&s_manual_present) && !movie && now - s_last_flip < 250)
        return;
    rec_outside_begin();
    int redraw = s_overlay.idle_present && s_overlay.idle_present(
        (uint32_t)now, s_last_flip ? (uint32_t)(now - s_last_flip) : 0, movie);
    if (xbox_FramebufferScanSource(&va, &pitch)) {
        Surface *s = scan_surface(va, pitch);
        present_surface(s, NULL);
        s_frame++;
        rec_outside_end();
        return;
    }
    if (s_shown && now - s_last_flip > 50) {
        uint32_t generation = s_shown->gen;
        if (!s_wb_pending)
            surface_sync(s_shown, 1);
        if (s_shown->gen != generation)
            s_shown->cpu_present_pending = 1;
        if (s_shown->cpu_present_pending || movie ||
            (redraw && now - s_last_present >= 33))
            present_surface(s_shown, NULL);
        else
            s_last_present = now;
    }
    rec_outside_end();
}
