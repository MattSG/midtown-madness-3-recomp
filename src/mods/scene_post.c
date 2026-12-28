/* The end-of-scene pass: occlusion, bounced light, sun contact shadows and shafts, bloom, debanding and edge
 * smoothing on the finished 3D scene. The shaders are in shaders/scene_post.hlsl.
 *
 * Where the scene ends: the race's fog step arms the pass for its target; the first draw to that target with
 * depth testing off and plain alpha blending after that is the first name tag or HUD piece (the lamp flares and
 * the game's own glow are additive), so the pass runs just before it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "env_range.h"
#include "scene_post.h"
#define MM3_POST_SHADERS(X) X(post_vs) X(light_ps) X(blur_ps) X(shafts_ps) X(down_ps) X(up_ps) X(compose_ps) X(aa_ps)
#include "mm3_post_vs.spirv.h"
#include "mm3_light_ps.spirv.h"
#include "mm3_blur_ps.spirv.h"
#include "mm3_shafts_ps.spirv.h"
#include "mm3_down_ps.spirv.h"
#include "mm3_up_ps.spirv.h"
#include "mm3_compose_ps.spirv.h"
#include "mm3_aa_ps.spirv.h"
#ifdef _WIN32
#include "mm3_post_vs.dxil.h"
#include "mm3_light_ps.dxil.h"
#include "mm3_blur_ps.dxil.h"
#include "mm3_shafts_ps.dxil.h"
#include "mm3_down_ps.dxil.h"
#include "mm3_up_ps.dxil.h"
#include "mm3_compose_ps.dxil.h"
#include "mm3_aa_ps.dxil.h"
#endif

extern int nv2a_sdlgpu_host_draw_replayable(const NvD3DState *, int (*)(const NvHostTarget *, void *),
                                            const void *, size_t);
extern void nv2a_sdlgpu_set_draw_hook(void (*)(const NvD3DState *));

enum { POST_VS, LIGHT, BLUR, SHAFTS, DOWN, UP, COMPOSE, AA, SHADERS };
enum { BLOOM_LEVELS = 6 };

static struct { float occlusion, bounce, contact, shafts, bloom, smooth, deband; } s_set;

/* ------------------------------------------------------------ GPU objects */

static SDL_GPUShader *s_shader[SHADERS];
static SDL_GPUGraphicsPipeline *s_pipe[SHADERS];
static SDL_GPUSampler *s_nearest, *s_linear;
static int s_failed;
typedef struct { SDL_GPUTexture *tex; uint32_t w, h; SDL_GPUTextureFormat format; } Image;
/* A set for each thread that draws the pass: the title's frame and one in between are recorded at the same time. */
static _Thread_local Image s_light, s_light2, s_shafts, s_bloom[BLOOM_LEVELS], s_full;

static int shader(SDL_GPUDevice *device, int id)
{
#define SPIRV(name) {mm3_##name##_spirv, sizeof mm3_##name##_spirv},
    static const struct { const void *code; size_t size; } spirv[] = { MM3_POST_SHADERS(SPIRV) };
    SDL_GPUShaderCreateInfo info = {0};
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
    info.code = spirv[id].code; info.code_size = spirv[id].size;
#ifdef _WIN32
#define DXIL(name) {mm3_##name##_dxil, sizeof mm3_##name##_dxil},
    static const struct { const void *code; size_t size; } dxil[] = { MM3_POST_SHADERS(DXIL) };
    if (SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_DXIL) {
        info.format = SDL_GPU_SHADERFORMAT_DXIL;
        info.code = dxil[id].code; info.code_size = dxil[id].size;
    }
#endif
#define NAME(name) #name,
    static const char *const names[] = { MM3_POST_SHADERS(NAME) };
    info.entrypoint = names[id];
    info.stage = id == POST_VS ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
    if (id != POST_VS) { info.num_samplers = 5; info.num_uniform_buffers = 1; }
    return (s_shader[id] = SDL_CreateGPUShader(device, &info)) != NULL;
}

static int post_init(SDL_GPUDevice *device)
{
    SDL_GPUSamplerCreateInfo sampler = {0};
    int i;
    if (s_failed || s_pipe[AA]) return !s_failed;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    s_nearest = SDL_CreateGPUSampler(device, &sampler);
    sampler.min_filter = sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    s_linear = SDL_CreateGPUSampler(device, &sampler);
    if (!s_nearest || !s_linear || !shader(device, POST_VS)) goto fail;
    for (i = LIGHT; i < SHADERS; ++i) {
        SDL_GPUGraphicsPipelineCreateInfo info = {0};
        SDL_GPUColorTargetDescription colour = {0};
        colour.format = i >= COMPOSE ? SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM : SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        if (i == UP) {                      /* each bloom level is added to the next larger one */
            colour.blend_state.enable_blend = true;
            colour.blend_state.src_color_blendfactor = colour.blend_state.dst_color_blendfactor =
                colour.blend_state.src_alpha_blendfactor = colour.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            colour.blend_state.color_blend_op = colour.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        }
        if (!shader(device, i)) goto fail;
        info.vertex_shader = s_shader[POST_VS]; info.fragment_shader = s_shader[i];
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.target_info.color_target_descriptions = &colour;
        info.target_info.num_color_targets = 1;
        if (!(s_pipe[i] = SDL_CreateGPUGraphicsPipeline(device, &info))) goto fail;
    }
    return 1;
fail:
    /* The game goes on without the pass; what was made is released with the device. */
    fprintf(stderr, "[MM3_POST] off: %s\n", SDL_GetError());
    s_failed = 1;
    return 0;
}

static int image(SDL_GPUDevice *device, Image *im, uint32_t w, uint32_t h, SDL_GPUTextureFormat format)
{
    SDL_GPUTextureCreateInfo info = {0};
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (im->tex && im->w == w && im->h == h) return 1;
    if (im->tex) SDL_ReleaseGPUTexture(device, im->tex);
    info.format = format;
    info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    info.width = im->w = w; info.height = im->h = h;
    info.layer_count_or_depth = info.num_levels = 1;
    return (im->tex = SDL_CreateGPUTexture(device, &info)) != NULL;
}

/* ------------------------------------------------------------- the passes */

typedef struct {                /* cbuffer Post */
    float size[4], proj[4], sun[4], disc[4], amount[4], source[4];
} Constants;
typedef struct { Mm3SceneCamera camera; int lit; } PostArgs;   /* plain data: replayed by frame interpolation */

static int pass(const NvHostTarget *t, int id, SDL_GPUTexture *to, uint32_t w, uint32_t h,
                SDL_GPUTexture *scene, SDL_GPUTexture *light, const Constants *k)
{
    SDL_GPUCommandBuffer *commands = t->context;
    SDL_GPUColorTargetInfo colour = {0};
    SDL_GPURenderPass *p;
    SDL_GPUViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    SDL_Rect scissor = {0, 0, (int)w, (int)h};
    SDL_GPUTextureSamplerBinding bind[5] = {
        {t->depth, s_nearest}, {scene, s_linear}, {light, s_linear},
        {s_set.bloom > 0 && id == COMPOSE ? s_bloom[0].tex : scene, s_linear},
        {k->disc[2] > 0 && id == COMPOSE ? s_shafts.tex : scene, s_linear}};
    colour.texture = to;
    colour.load_op = id == UP ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_DONT_CARE;
    colour.store_op = SDL_GPU_STOREOP_STORE;
    colour.cycle = id != UP && to != t->colour;
    if (!(p = SDL_BeginGPURenderPass(commands, &colour, 1, NULL))) return 0;
    SDL_SetGPUViewport(p, &vp); SDL_SetGPUScissor(p, &scissor);
    SDL_BindGPUGraphicsPipeline(p, s_pipe[id]);
    SDL_BindGPUFragmentSamplers(p, 0, bind, 5);
    SDL_PushGPUFragmentUniformData(commands, 0, k, sizeof *k);
    SDL_DrawGPUPrimitives(p, 3, 1, 0, 0);
    SDL_EndGPURenderPass(p);
    return 1;
}

static int post_draw(const NvHostTarget *t, void *user)
{
    const PostArgs *a = user;
    const Mm3SceneCamera *c = &a->camera;
    SDL_GPUDevice *device = t->device;
    uint32_t w = t->width, h = t->height, div = (h + 1079) / 1080, i;
    const SDL_GPUTextureFormat hdr = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
    float strength = fminf(1, (c->sun_rgb[0] * .299f + c->sun_rgb[1] * .587f + c->sun_rgb[2] * .114f) / .4f);
    int light, ok = 1;
    Constants k = {{(float)w, (float)h, 1.f / w, 1.f / h}};
    if (!post_init(device)) return 0;
    k.proj[0] = 1 / c->projection_x; k.proj[1] = 1 / c->projection_y;
    k.proj[2] = c->depth_to_world * (t->depth_bits == 16 ? 65536.f : 16777216.f);
    k.proj[3] = c->projection_y * h * .5f;
    k.sun[0] = -c->sun[0]; k.sun[1] = -c->sun[1]; k.sun[2] = -c->sun[2];
    k.sun[3] = a->lit ? s_set.contact * strength : 0;
    k.source[3] = s_set.deband;
    k.amount[0] = a->lit ? s_set.occlusion : 0; k.amount[1] = a->lit ? s_set.bounce : 0;
    k.amount[2] = s_set.bloom; k.amount[3] = (float)div;
    if (a->lit && s_set.shafts > 0 && c->disc[2] > .2f) {
        float x = c->disc[0] / c->disc[2] * c->projection_x, y = c->disc[1] / c->disc[2] * c->projection_y;
        float out = fmaxf(0, fmaxf(fabsf(x), fabsf(y)) - 1);
        k.disc[0] = x * .5f + .5f; k.disc[1] = .5f - y * .5f;
        k.disc[2] = s_set.shafts * strength * fmaxf(0, 1 - out * 2);   /* fades as the disc leaves the view */
    }
    light = k.amount[0] + k.amount[1] + k.sun[3] > 0;
    if (!image(device, &s_full, w, h, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM)) return 0;
    if (light) ok = ok && image(device, &s_light, w / div, h / div, hdr) && image(device, &s_light2, w / div, h / div, hdr) &&
        pass(t, LIGHT, s_light.tex, s_light.w, s_light.h, t->colour, t->colour, &k) &&
        pass(t, BLUR, s_light2.tex, s_light2.w, s_light2.h, t->colour, s_light.tex, &k);
    if (k.disc[2] > 0) ok = ok && image(device, &s_shafts, w / (div * 4), h / (div * 4), hdr) &&
        pass(t, SHAFTS, s_shafts.tex, s_shafts.w, s_shafts.h, t->colour, t->colour, &k);
    if (s_set.bloom > 0) {
        for (i = 0; ok && i < BLOOM_LEVELS; ++i) {
            Constants b = k;
            b.source[0] = 1.f / (i ? s_bloom[i - 1].w : w); b.source[1] = 1.f / (i ? s_bloom[i - 1].h : h);
            b.source[2] = i == 0;
            ok = image(device, &s_bloom[i], w >> (i + 1), h >> (i + 1), hdr) &&
                 pass(t, DOWN, s_bloom[i].tex, s_bloom[i].w, s_bloom[i].h, i ? s_bloom[i - 1].tex : t->colour, t->colour, &b);
        }
        for (i = BLOOM_LEVELS - 1; ok && i > 0; --i) {
            Constants b = k;
            b.source[0] = 1.f / s_bloom[i].w; b.source[1] = 1.f / s_bloom[i].h;
            ok = pass(t, UP, s_bloom[i - 1].tex, s_bloom[i - 1].w, s_bloom[i - 1].h, s_bloom[i].tex, t->colour, &b);
        }
    }
    ok = ok && pass(t, COMPOSE, s_full.tex, w, h, t->colour, light ? s_light2.tex : t->colour, &k);
    if (!ok) return 0;
    if (s_set.smooth > 0) ok = pass(t, AA, t->colour, w, h, s_full.tex, s_full.tex, &k);
    else {
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(t->context);
        SDL_GPUTextureLocation from = {s_full.tex}, to = {t->colour};
        SDL_CopyGPUTextureToTexture(copy, &from, &to, w, h, 1, false);
        SDL_EndGPUCopyPass(copy);
    }
    {
        static unsigned logged;
        if (!logged++) fprintf(stderr, "[MM3_POST] %ux%u light 1/%u sun %.2f,%.2f,%.2f rgb %.2f,%.2f,%.2f\n", w, h, div,
            k.sun[0], k.sun[1], k.sun[2], c->sun_rgb[0], c->sun_rgb[1], c->sun_rgb[2]);
    }
    return ok;
}

/* ---------------------------------------------------- the end of the scene */

static struct { int on; uint32_t target; PostArgs args; } s_arm;

static void before_draw(const NvD3DState *st)
{
    if (!s_arm.on || st->color_addr != s_arm.target || st->depth_test || !st->blend_enable ||
        st->blend_sfactor != 0x302 || st->blend_dfactor != 0x303) return;
    s_arm.on = 0;
    nv2a_sdlgpu_host_draw_replayable(st, post_draw, &s_arm.args, sizeof s_arm.args);
}

void mm3_scene_post_arm(const NvD3DState *st, const Mm3SceneCamera *c)
{
    const float *f = (const float *)c;
    float n = c->sun[0] * c->sun[0] + c->sun[1] * c->sun[1] + c->sun[2] * c->sun[2];
    unsigned i;
    int lit = fabsf(n - 1) < .05f && c->depth_to_world > 0 && c->projection_x > 0 && c->projection_y > 0;
    for (i = 0; i < sizeof *c / sizeof *f; ++i) lit = lit && isfinite(f[i]);
    /* Two views on one target before any 2D (split screen): one camera does not describe the image. */
    if (s_arm.on && s_arm.target == st->color_addr) lit = 0;
    s_arm.args.camera = *c;
    s_arm.args.lit = lit;
    s_arm.target = st->color_addr;
    s_arm.on = 1;
}

void mm3_scene_post_init(void)
{
    s_set.occlusion = recomp_env_float_in_range("MM3_POST", "RECOMP_CONTACT_AO", 0, 0, 1);
    s_set.bounce = recomp_env_float_in_range("MM3_POST", "MM3_BOUNCE_LIGHT", 0, 0, 2);
    s_set.contact = recomp_env_float_in_range("MM3_POST", "MM3_CONTACT_SHADOWS", 0, 0, 1);
    s_set.shafts = recomp_env_float_in_range("MM3_POST", "MM3_SUN_SHAFTS", 0, 0, 4);
    s_set.bloom = recomp_env_float_in_range("MM3_POST", "MM3_BLOOM", 0, 0, 1);
    s_set.smooth = recomp_env_long_in_range("MM3_POST", "RECOMP_MSAA", 1, 1, 16) > 1;   /* the anti-aliasing setting */
    s_set.deband = recomp_env_float_in_range("MM3_POST", "MM3_DEBAND", 0, 0, 1);
    if (s_set.occlusion + s_set.bounce + s_set.contact + s_set.shafts + s_set.bloom + s_set.smooth + s_set.deband > 0)
        nv2a_sdlgpu_set_draw_hook(before_draw);
}
