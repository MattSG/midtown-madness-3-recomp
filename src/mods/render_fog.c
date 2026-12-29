#include <math.h>
#include <stdio.h>
#include <string.h>
#include "env_range.h"
#include "render_fog.h"
#include "render_fog_sdlgpu.h"

extern int nv2a_sdlgpu_host_draw_replayable(const NvD3DState *, int (*)(const NvHostTarget *, void *),
                                            const void *, size_t);

/* Plain data only: frame interpolation keeps a copy and draws the pass again (nv2a_sdlgpu.c). */
typedef struct {
    float scale, start, end, density;
    uint32_t argb, flags;
    float sky[4];
    float view[4];   /* x, y, width, height of the view, as parts of the target */
} FogArgs;

static struct {
    int ready;
    float start, end, density;
} fog_settings;

static void fog_load_settings(void)
{
    if (fog_settings.ready) return;
    fog_settings.start = recomp_env_float_in_range("MM3_FOG", "RECOMP_FOG_START", 0, 0, .95f);
    fog_settings.end = recomp_env_float_in_range("MM3_FOG", "RECOMP_FOG_END", 0, 0, 1);
    fog_settings.density = recomp_env_float_in_range("MM3_FOG", "RECOMP_FOG_DENSITY", 1, .05f, 4);
    fog_settings.ready = 1;
}
/* The player's own part of the picture: with split screen the pass runs once for each, and must not touch the
 * others. The window clip counts pixels, the surface clip samples. */
static void fog_view(const NvD3DState *st, float view[4])
{
    uint32_t aa = st->surface_format >> 12 & 15, x0 = st->wclip_h[0] & 0xFFF, y0 = st->wclip_v[0] & 0xFFF;
    uint32_t x1 = (st->wclip_h[0] >> 16 & 0xFFF) + 1, y1 = (st->wclip_v[0] >> 16 & 0xFFF) + 1;
    uint32_t w = (st->clip_x + st->clip_w) / (aa ? 2 : 1), h = (st->clip_y + st->clip_h) / (aa == 2 ? 2 : 1);
    view[0] = view[1] = 0; view[2] = view[3] = 1;
    if (st->wclip_type & 1 || st->wclip_mask != 1 || !w || !h) return;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x0 >= x1 || y0 >= y1) return;
    view[0] = (float)x0 / w; view[1] = (float)y0 / h;
    view[2] = (float)(x1 - x0) / w; view[3] = (float)(y1 - y0) / h;
}
static int fog_target(const NvHostTarget *target,void *user)
{
    const FogArgs *a = user;
    float params[16] = {a->start,1.f/(a->end-a->start),
        a->scale*(target->depth_bits == 16 ? 65536.f : 16777216.f),
        (a->flags & MM3_FOG_SKY_FILL) ? 1.f : 0.f,
        ((a->argb>>16)&255)/255.f,((a->argb>>8)&255)/255.f,(a->argb&255)/255.f,0,
        0,0,0,0, a->density};
    if (a->flags & MM3_FOG_SKY_FADE) {
        params[8] = 2.f*a->sky[0]/(target->width*a->view[2]);
        params[9] = -2.f*a->sky[1]/(target->height*a->view[3]);
        params[10] = a->sky[2]-a->sky[0]*(1+2*a->view[0]/a->view[2])+a->sky[1]*(1+2*a->view[1]/a->view[3]); params[11] = a->sky[3];
    }
    if (!isfinite(params[1]) || !isfinite(params[2]) || !isfinite(params[8]) ||
        !isfinite(params[9]) || !isfinite(params[10])) return 0;
    int drawn = mm3_fog_draw(target,params,a->view,(a->flags & MM3_FOG_SKY_MASK) != 0);
    static unsigned logged;
    if (drawn && !logged++) fprintf(stderr,"[MM3_FOG] pass %ux%u depth-bits=%u samples=%u\n",
        target->width,target->height,target->depth_bits,target->samples);
    return drawn;
}
void mm3_render_fog(const NvD3DState *state,float depth_to_world,float far_clip,
                    float start,float end,uint32_t argb,uint32_t flags,const float sky[4])
{
    if ((flags & MM3_FOG_SKY_FADE) && (!sky || !isfinite(sky[0]) || !isfinite(sky[1]) ||
        !isfinite(sky[2]) || !isfinite(sky[3]) || sky[3] <= 0)) return;
    if (!isfinite(depth_to_world) || !isfinite(far_clip) || !isfinite(start) || !isfinite(end) ||
        depth_to_world <= 0 || far_clip <= 0 || start < 0 || end <= start || end > far_clip || !state) return;
    fog_load_settings();
    float adjusted_start = fog_settings.start > 0 ? far_clip * fog_settings.start : start;
    float adjusted_end = fog_settings.end > 0 ? far_clip * fog_settings.end : end;
    if (adjusted_end - adjusted_start >= far_clip * .01f) {
        start = adjusted_start;
        end = adjusted_end;
    }
    FogArgs args = {depth_to_world, start, end, fog_settings.density, argb, flags, {0,0,0,0}, {0,0,1,1}};
    fog_view(state,args.view);
    if (sky) memcpy(args.sky,sky,sizeof args.sky);
    nv2a_sdlgpu_host_draw_replayable(state,fog_target,&args,sizeof args);
}
