/* Actual production MM3 fog over the generic renderer's GPU fixture. */
#define main generic_bindings_main
#include "renderer_bindings.c"
#undef main
#include "mods/render_fog.c"           /* include path: src */
#include "mods/scene_post.h"
static uint32_t native_fog_pixel(NvD3DState *st, float depth, float start)
{
    float rhw = 1.f / (depth * 16777216.f);
    float positions[3][4] = { { 8, 8, 0, 0 }, { 56, 8, 0, 0 }, { 8, 56, 0, 0 } };
    NvD3DAttrib attr[16] = {0};
    float def[16][4] = { { 0 } };
    uint32_t idx[3] = { 0, 1, 2 }, pixels[64 * 64], alpha, colour, masked_colour;
    unsigned i;
    for (i = 0; i < 3; ++i) {
        positions[i][3] = rhw;
        positions[i][2] = (1000.f / 990.f - 10.f / (990.f * depth)) * 16777215.f;
    }
    attr[0] = (NvD3DAttrib){ 1, 2, 4, 16, (const uint8_t *)positions };
    def[3][0] = 1; def[3][3] = .5f;
    nv2a_d3d_clear(st, 0xF1, 0x80FF0000, 0xFFFFFF00, 0, 0, 63, 63);
    if (depth < 1)   /* the sky is what nothing was drawn on; a shape out there counts as scenery */
        nv2a_d3d_draw_ub(st, NV_D3D_TRIANGLES, attr, def, 0, idx, 3, 0, 2, NULL);
    read_target(pixels);
    alpha = pixels[16 * 64 + 16] >> 24;
    /* At the postprocess marker, UI/glare setup may already have disabled
     * W-buffer writes. The stored scene depth still contains linear W. */
    {
        NvD3DState post = *st;
        post.z_perspective = 0; post.depth_mask = 0;
        mm3_render_fog(&post, 1000.f / 16777216.f, 1000, start, 800, 0xFF0000FF, 0, NULL);
        read_target(pixels);
        CHECK((pixels[16 * 64 + 16] >> 24) == alpha);   /* fog preserves destination alpha */
        colour = pixels[16 * 64 + 16] & 0xFFFFFF;
        mm3_render_fog(&post, 1000.f / 16777216.f, 1000, start, 800, 0xFF0000FF,
                              MM3_FOG_SKY_MASK, NULL);
        read_target(pixels);
        CHECK((pixels[16 * 64 + 16] >> 24) == (isfinite(start) ? (depth >= .99999f ? 255u : 0u) : alpha));
        masked_colour = pixels[16 * 64 + 16] & 0xFFFFFF;
        /* The next panorama draw must affect sky alone, never nearby geometry. */
        post.depth_test = 0; post.blend_enable = 1;
        post.blend_sfactor = 0x304; post.blend_dfactor = 0x305;
        triangle(&post, 1, 0);
        read_target(pixels);
        if (isfinite(start))
            CHECK((pixels[16 * 64 + 16] & 0xFFFFFF) == (depth >= .99999f ? 0x00FF00 : masked_colour));
    }
    return colour;
}

static void test_native_fog(void)
{
    NvD3DState st = draw_state();
    uint32_t pixels[64 * 64], middle, distant;
    unsigned plane;
    st.z_perspective = 1; st.depth_mask = 1;
    CHECK(native_fog_pixel(&st, .1f, 200) == 0xFF0000);
    middle = native_fog_pixel(&st, .5f, 200);
    CHECK(abs((int)(middle >> 16) - 81) <= 2 && abs((int)(middle & 255) - 174) <= 2);
    distant = native_fog_pixel(&st, .8f, 200);
    CHECK((distant >> 16) <= 4 && (distant & 255) >= 251);
    CHECK(native_fog_pixel(&st, 1, 200) == 0xFF0000);     /* default keeps clear/sky colour */
    mm3_render_fog(&st, 1000.f / 16777216.f, 1000, 200, 800, 0xFF0000FF, MM3_FOG_SKY_FILL, NULL);
    read_target(pixels);
    CHECK((pixels[16 * 64 + 16] & 0xFFFFFF) == 0x0000FF);  /* no panorama: clear depth becomes untextured air */
    /* The sky mask fades continuously above the camera's world horizon. */
    {
        const float sky_planes[2][4] = { { 0, 1, 0, 1 }, { .6f, .8f, -.1f, 1 } };
        for (plane = 0; plane < 2; ++plane) {
            unsigned x, y;
            int sky_alpha;
            NvD3DState panorama;
            nv2a_d3d_clear(&st, 0xF1, 0xFF0000FF, 0xFFFFFF00, 0, 0, 63, 63);
            mm3_render_fog(&st, 1000.f / 16777216.f, 1000, 200, 800, 0xFF0000FF,
                                  MM3_FOG_SKY_MASK | MM3_FOG_SKY_FADE, sky_planes[plane]);
            read_target(pixels);
            for (y = 0; y < 64; ++y)
                for (x = 0; x < 64; ++x) {
                    float h = sky_planes[plane][0] * (2.f * (x + .5f) / 64 - 1) +
                              sky_planes[plane][1] * (1.f - 2.f * (y + .5f) / 64) + sky_planes[plane][2];
                    float fade = fminf(1, fmaxf(0, h));
                    int expected = (int)roundf(255 * fade * fade * (3 - 2 * fade));
                    CHECK(abs((int)(pixels[y * 64 + x] >> 24) - expected) <= 1);
                }
            sky_alpha = pixels[16 * 64 + 16] >> 24;
            panorama = st;
            panorama.depth_test = panorama.depth_mask = 0;
            panorama.blend_enable = 1; panorama.blend_sfactor = 0x304; panorama.blend_dfactor = 0x305;
            triangle(&panorama, 1, 0);
            read_target(pixels);
            CHECK(abs((int)((pixels[16 * 64 + 16] >> 8) & 255) - sky_alpha) <= 1);
            CHECK(abs((int)(pixels[16 * 64 + 16] & 255) - (255 - sky_alpha)) <= 1);
        }
    }
    /* Split screen: one player's pass keeps to that player's part, its sky fade measured across that part. */
    {
        NvD3DState view = st;
        uint32_t before[64 * 64];
        unsigned x, y;
        nv2a_d3d_clear(&st, 0xF1, 0x80FF0000, 0xFFFFFF00, 0, 0, 63, 63);
        read_target(before);
        view.wclip_mask = 1; view.wclip_h[0] = 63u << 16 | 32u; view.wclip_v[0] = 31u << 16;
        mm3_render_fog(&view, 1000.f / 16777216.f, 1000, 200, 800, 0xFF0000FF,
                       MM3_FOG_SKY_MASK | MM3_FOG_SKY_FILL | MM3_FOG_SKY_FADE, (const float[4]){ .6f, .8f, -.1f, 1 });
        read_target(pixels);
        for (y = 0; y < 64; ++y)
            for (x = 0; x < 64; ++x) {
                float h = .6f * (2.f * (x - 32 + .5f) / 32 - 1) + .8f * (1.f - 2.f * (y + .5f) / 32) - .1f;
                float fade = fminf(1, fmaxf(0, h));
                if (x < 32 || y >= 32) CHECK(pixels[y * 64 + x] == before[y * 64 + x]);
                else CHECK((pixels[y * 64 + x] & 0xFFFFFF) == 0x0000FF &&
                           abs((int)(pixels[y * 64 + x] >> 24) - (int)roundf(255 * fade * fade * (3 - 2 * fade))) <= 1);
            }
    }
    CHECK(native_fog_pixel(&st, .8f, NAN) == 0xFF0000);
    native_fog_pixel(&st, .8f, 200);
    st.depth_test = 0; st.depth_mask = 0;
    triangle(&st, 1, 0);
    read_target(pixels);
    CHECK((pixels[16 * 64 + 16] & 0xFFFFFF) == 0x00FF00);  /* UI RGB after the pass stays unchanged */
    puts("PASS: dedicated fog pass reads depth, preserves near/sky/alpha, optionally rebuilds skyline alpha, fades mid/far, rejects invalid ranges, and restores subsequent UI rendering");
}

static void test_fog_settings(void)
{
    NvD3DState state = draw_state();
    uint32_t original, light;
    state.z_perspective = state.depth_mask = 1;
    original = native_fog_pixel(&state, .5f, 200);
    fog_settings.density = .4f;
    light = native_fog_pixel(&state, .5f, 200);
    CHECK((light >> 16) > (original >> 16));
    fog_settings.start = .6f; fog_settings.end = .95f;
    CHECK(native_fog_pixel(&state, .5f, 200) == 0xFF0000);
    fog_settings.start = .95f; fog_settings.end = .6f;
    CHECK(native_fog_pixel(&state, .5f, 200) == light);
    fog_settings.start = fog_settings.end = 0;
    fog_settings.density = 1;
    puts("PASS: fog range and density");
}

/* A flat quad over x0..x1, y 8..56 at a depth of 0..1 (1000 m). */
static void plane(const NvD3DState *st, float x0, float x1, float depth, float grey, float alpha)
{
    float w = 1.f / (depth * 16777216.f);
    float z = (1000.f / 990.f - 10.f / (990.f * depth)) * 16777215.f;
    float positions[4][4] = {{x0,8,z,w}, {x1,8,z,w}, {x0,56,z,w}, {x1,56,z,w}};
    NvD3DAttrib attr[16] = {0};
    float def[16][4] = {{0}};
    uint32_t indices[] = {0,1,2,2,1,3};
    attr[0] = (NvD3DAttrib){1,2,4,16,(const uint8_t *)positions};
    def[3][0] = def[3][1] = def[3][2] = grey; def[3][3] = alpha;
    nv2a_d3d_draw_ub(st, NV_D3D_TRIANGLES, attr, def, 0, indices, 6, 0, 3, NULL);
}

/* A near plane beside a far one, then one HUD quad; the scene as it is with the pass off or on. */
static void post_scene(uint32_t pixels[64 * 64], int armed)
{
    static const Mm3SceneCamera camera = {1000.f / 16777216.f, 1.25f, 1.25f, {0, -1, 0}, {.6f, .5f, .4f}, {0, .24f, -.97f}};
    NvD3DState st = draw_state(), hud;
    st.z_perspective = st.depth_mask = st.depth_test = 1;
    nv2a_d3d_clear(&st, 0xF1, 0x80404040, 0xFFFFFF00, 0, 0, 63, 63);
    plane(&st, 8, 32, .0100f, .3f, .5f);
    plane(&st, 32, 56, .0104f, .3f, .5f);      /* 40 cm behind it, 10 m away */
    if (armed) mm3_scene_post_arm(&st, &camera);
    hud = st;
    hud.depth_test = hud.depth_mask = 0;
    hud.blend_enable = 1; hud.blend_sfactor = 1; hud.blend_dfactor = 1;
    plane(&hud, 8, 9, .5f, 0, 0);              /* additive, a lamp flare: still the scene */
    hud.blend_sfactor = 0x302; hud.blend_dfactor = 0x303;
    plane(&hud, 50, 54, .5f, 1, 1);
    read_target(pixels);
}

static void test_scene_post(void)
{
    static uint32_t before[64 * 64], after[64 * 64];
    unsigned i;
    post_scene(before, 0);
    test_setenv("RECOMP_CONTACT_AO", "1");
    mm3_scene_post_init();
    post_scene(after, 0);
    CHECK(!memcmp(before, after, sizeof before));                       /* no race camera: nothing runs */
    post_scene(after, 1);
    CHECK((after[28*64+34] & 255) + 4 < (before[28*64+34] & 255));       /* the far plane beside the step */
    CHECK(abs((int)(after[28*64+16] & 255) - (int)(before[28*64+16] & 255)) <= 1);   /* a flat surface */
    CHECK((after[2*64+2] & 0xFFFFFF) == (before[2*64+2] & 0xFFFFFF));    /* the sky */
    CHECK((after[28*64+52] & 0xFFFFFF) == 0xFFFFFF);                     /* the HUD comes after the pass */
    test_setenv("MM3_BOUNCE_LIGHT", "1"); test_setenv("MM3_CONTACT_SHADOWS", "1"); test_setenv("MM3_SUN_SHAFTS", "1");
    test_setenv("MM3_BLOOM", "1"); test_setenv("MM3_DEBAND", "1"); test_setenv("RECOMP_MSAA", "4");
    mm3_scene_post_init();
    post_scene(after, 1);
    for (i = 0; i < 64 * 64; ++i) CHECK((after[i] >> 24) == (before[i] >> 24));      /* the game reads this alpha */
    CHECK((after[28*64+52] & 0xFFFFFF) == 0xFFFFFF);
    puts("PASS: the end-of-scene pass runs once before the HUD, shades steps but not flat ground or sky, and keeps alpha");
}

int main(void) {
 test_setenv("RECOMP_RENDER_SCALE","1"); test_setenv("RECOMP_ASPECT","4:3");
 test_setenv("RECOMP_FPS_LIMIT","0"); CHECK(nv2a_d3d_init()); test_native_fog(); test_fog_settings(); test_scene_post(); return 0;
}
