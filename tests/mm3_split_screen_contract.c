#define _CRT_SECURE_NO_WARNINGS
#include <assert.h>
#include <stdio.h>
#include "../src/mods/split_screen.c"
#include "../src/mods/split_audit.c"
#include "../src/mods/car_lights.c"

ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp;
static unsigned char memory[0x500000];
enum { R = 0x10000, REC0 = 0x11000, REC1 = 0x12000, STACK = 0x13000, GRECT = 0x14000, GSCREEN = 0x15000, GOUT = 0x16000 };
static float xs[4], ys[4];
static unsigned draws, passes;
static uint32_t second_camera, piece_rect;

uint32_t mm3_split_players(void) { return 4; }
size_t g_xbox_map_size = sizeof memory;
/* The title's own: two words for all the views, the second for every view but the first. */
void sub_000DEA67_original(void) {
    uint32_t word = g_ecx + (MEM32(g_esp + 8) ? 0x38 : 0x34);
    if (!(MEM32(word) & 4)) MEM32(word) = MEM8(g_esp + 4) ? MEM32(word) | 1 : MEM32(word) & ~1u;
    g_esp += 12;
}
void sub_000DE5BC_original(void) { g_eax = MEM32(g_ecx + (MEM32(g_esp + 4) ? 0x38 : 0x34)) & 1; g_esp += 8; }
void sub_000DE5A8_original(void) { g_eax = MEM32(MEM32(g_ecx + 4) + 0x11c + 4 * MEM32(g_esp + 4)) & 2; g_esp += 8; }
void sub_000DFE41_original(void) {
    uint32_t car = g_ecx, esp = g_esp, hide = MEM8(esp + 4), word = car + 0x11c + 4 * MEM32(esp + 8);
    g_esp -= 12; MEM32(g_esp + 4) = hide; MEM32(g_esp + 8) = MEM32(esp + 8);
    sub_000DEA67();
    MEM32(word) = hide ? MEM32(word) | 1 : MEM32(word) & ~1u;
    g_esp = esp + 12;
}
void sub_000CF2DA_original(void) { MEMF(g_ecx + 0x80) += MEMF(MEM32(0x3C55A0) + 0x1BC); }
#define STUB(n) void n(void) {}
STUB(sub_001E44B6_original) STUB(sub_001F3163_original)
STUB(sub_001A6CE3_original) STUB(sub_001A6875_original) STUB(sub_0011FE40_original)
STUB(sub_00120855_original) STUB(sub_000C5D0D_original) STUB(sub_00102106_original)
STUB(sub_001F34F7_original) STUB(sub_0011C368_original) STUB(sub_000C5C27)
STUB(sub_000383AC) STUB(sub_000383BD) STUB(sub_001EB222) STUB(sub_001F3830) STUB(sub_001F47E4)
void sub_00069807_original(void) { xs[draws] = MEMF(g_esp + 4); ys[draws++] = MEMF(g_esp + 8); }
static void piece(void) {
    uint32_t esp = g_esp;
    g_esp = STACK - 0x100;
    MEMF(g_esp + 4) = MEMF(piece_rect) + 320.0f;
    MEMF(g_esp + 8) = MEMF(piece_rect + 4) + 240.0f;
    sub_00069807();
    g_esp = esp;
}
void sub_00115015_original(void) { piece(); }
void sub_00115B9E_original(void) { piece(); }
void sub_00114DA0_original(void) { piece(); }
void sub_0011D808_original(void) { piece(); }
void sub_0023F09B_original(void) { piece(); }
void sub_001155DD_original(void) { if (++passes == 2) second_camera = MEM32(R + 0x54); }

static void setup(unsigned n) {
    unsigned i;
    MEM32(RENDERER) = R; MEM32(R + 0x90) = 1; MEM32(R + 0x50) = n;
    MEM32(R + 0x78) = REC0; MEM32(R + 0x7c) = REC1;
    for (i = 0; i < 4; ++i) MEM32(R + 0x54 + 4 * i) = 100 + i;
    for (i = 0; i < RECORD / 4; ++i) { MEM32(REC0 + 4*i) = 1000+i; MEM32(REC1 + 4*i) = 2000+i; s_hud[2].record[i] = 3000+i; s_hud[3].record[i] = 4000+i; }
    for (i = 0; i < 8; ++i) MEM32(MARKS + 4*i) = 5000+i;
    for (i = 0; i < 4; ++i) { s_hud[2].marks[i] = 6000+i; s_hud[3].marks[i] = 7000+i; }
    g_esp = STACK; piece_rect = GRECT; draws = passes = 0;
    MEM32(STACK + 12) = MEM32(STACK + 16) = GRECT;
}
static void in_cell(unsigned i, unsigned cell) {
    assert(xs[i] >= (float)((cell & 1) * 320) && xs[i] < (float)(((cell & 1) + 1) * 320));
    assert(ys[i] >= (float)((cell / 2) * 240) && ys[i] < (float)((cell / 2 + 1) * 240));
}
static void hide(uint32_t car, uint32_t on, uint32_t view) {
    g_esp = STACK; g_ecx = car; MEM32(STACK + 4) = on; MEM32(STACK + 8) = view; sub_000DFE41(); assert(g_esp == STACK + 12);
}
static uint32_t hidden(uint32_t car, uint32_t view) {
    g_esp = STACK; g_ecx = car; MEM32(STACK + 4) = view; sub_000DE5BC(); assert(g_esp == STACK + 8); return g_eax;
}
/* Every set of views that hide a car: only they do, and what is past the car's two words stays. */
static void cars(void) {
    enum { CAR = 0x17000, PART = 0x18000 };
    uint32_t set, v;
    MEM32(CAR + 0x124) = 3; MEM32(CAR + 0x128) = 0; MEM32(PART + 4) = CAR;
    for (set = 0; set < 16; ++set) {
        for (v = 0; v < 4; ++v) hide(CAR, set >> v & 1, v);
        for (v = 0; v < 4; ++v) assert(hidden(CAR, v) == (set >> v & 1));
        for (v = 0; v < 4; ++v) {               /* as the seam marks a car out of sight */
            uint32_t word = MM3_SPLIT_CAR(CAR, v);
            MEM32(word) = set >> v & 1 ? MEM32(word) | MM3_SPLIT_BIT(2, v) : MEM32(word) & ~MM3_SPLIT_BIT(2, v);
        }
        for (v = 0; v < 4; ++v) {
            g_esp = STACK; g_ecx = PART; MEM32(STACK + 4) = v; sub_000DE5A8();
            assert(g_eax == (set >> v & 1) * 2 && g_esp == STACK + 8 && hidden(CAR, v) == (set >> v & 1));
        }
        assert(MEM32(CAR + 0x124) == 3 && MEM32(CAR + 0x128) == 0);
    }
    MEM32(CAR + 0x34) = MEM32(CAR + 0x38) = 4;  /* always hidden: left alone */
    hide(CAR, 1, 2); hide(CAR, 1, 3);
    assert(MEM32(CAR + 0x34) == 4 && MEM32(CAR + 0x38) == 4);
}
/* A lamp turns once a picture, in however many views and from whichever it is seen. */
static void lamps(void) {
    enum { LAMP = 0x19000, CITY = 0x1A000 };
    uint32_t n, v, seen, update;
    MEM32(0x3C55A0) = CITY; MEMF(CITY + 0x1BC) = 0.5f;
    for (n = 2; n <= 4; ++n) for (seen = 1; seen < 1u << n; ++seen) {
        setup(n); mm3_split_count = n; MEMF(LAMP + 0x80) = MEMF(LAMP + 0x180) = 0;
        for (update = 1; update <= 5; ++update) {
            for (v = 0; v < n; ++v) {
                mm3_split_view = v; mm3_split_rect(GOUT, GSCREEN);
                if (seen >> v & 1) { g_ecx = LAMP; sub_000CF2DA(); g_ecx = LAMP + 0x100; sub_000CF2DA(); }
            }
            assert(MEMF(LAMP + 0x80) == update * 0.5f && MEMF(LAMP + 0x180) == update * 0.5f && MEMF(CITY + 0x1BC) == 0.5f);
        }
    }
    MEM32(R + 0x90) = 0; g_ecx = LAMP;          /* the whole screen: as the title does it */
    sub_000CF2DA(); sub_000CF2DA();
    assert(MEMF(LAMP + 0x80) == 3.5f);
}
/* The audit's eye: what steps alike in two or more views, not what flips or stands still. */
static void audit(void) {
    float f[4] = {100.0f, 100.2094f, 100.4188f, 100.6283f}, one[4] = {1, 1, 1, 2}, flip[4] = {0, 1, 0, 1}, step;
    uint32_t at[4], count[4] = {7, 8, 9, 10}, some[4] = {7, 7, 8, 9};
    memcpy(at, f, 16); assert(mm3_split_view_step(at, 4, &step) == 2 && fabsf(step - 0.2094f) < 1e-3f);
    assert(mm3_split_view_step(count, 4, &step) == 1 && step == 1 && mm3_split_view_step(some, 4, &step) == 1);
    memcpy(at, one, 16); assert(!mm3_split_view_step(at, 4, &step));
    memcpy(at, flip, 16); assert(!mm3_split_view_step(at, 4, &step));
    assert(mm3_split_too_fast(4 / 30.0f, 1 / 30.0f, 4) && mm3_split_too_fast(-0.837758f, 1 / 30.0f, 4));
    assert(!mm3_split_too_fast(1 / 30.0f, 1 / 30.0f, 4) && !mm3_split_too_fast(0.2094395f, 1 / 30.0f, 4));
}
int main(void) {
    unsigned n, p, i, pass;
    void (*status[])(void) = {sub_00115015, sub_00115B9E, sub_00114DA0};
    void (*pieces[])(void) = {sub_0011D808, sub_0023F09B};
    const unsigned nargs[] = {9, 7, 6};
    g_xbox_mem_offset = (ptrdiff_t)memory;
    MEM32(GSCREEN) = MEM32(GSCREEN + 4) = 0; MEM32(GSCREEN + 8) = 640; MEM32(GSCREEN + 12) = 480;
    for (n = 2; n <= 4; ++n) for (p = 0; p < n; ++p) {
        unsigned cell = n == 2 ? 2*p : n == 3 && p ? p+1 : p;
        int full = n == 2 || (n == 3 && !p);
        mm3_split_count = n; mm3_split_view = p; mm3_split_rect(GOUT, GSCREEN);
        assert(MEM32(GOUT) == (cell & 1)*320 && MEM32(GOUT+4) == (cell/2)*240);
        assert(MEM32(GOUT+8) == (full ? 640u : 320u) && MEM32(GOUT+12) == 240);
        assert(mm3_split_aspect() == (full ? 2.0f : 1.0f) && mm3_split_fov() == (full ? 0.5f : 1.0f));
        assert(mm3_split_choice(p) == (p & 1));
    }
    for (n = 2; n <= 4; ++n) for (i = 0; i < 3; ++i) for (pass = 0; pass < 2; ++pass) for (p = 0; p < 2; ++p) {
        unsigned player = pass*2+p, cell = n == 3 && player ? player+1 : player;
        if (player >= n || (n == 2 && pass)) continue;
        setup(n); s_two = pass; MEMF(GRECT) = -270; MEMF(GRECT+4) = p ? -35.0f : -240.0f;
        status[i](); assert(draws == 1);
        if (n == 2 || (n == 3 && player == 0)) assert(xs[0] == 50 && ys[0] == (p ? 205 : 0));
        else in_cell(0, cell);
    }
    s_two = 0;
    for (n = 2; n <= 4; ++n) for (i = 0; i < 2; ++i) for (p = 0; p < 2; ++p) {
        setup(n); MEMF(GRECT) = -270; MEMF(GRECT+4) = p ? 1.0f : -1.0f;
        pieces[i](); assert(draws == (n > p+2 ? 2u : 1u));
        if (n == 2 || (n == 3 && p == 0)) assert(xs[0] == 50 && ys[0] == (p ? 241 : 239));
        else in_cell(0, n == 3 ? p+1 : p);
        if (draws == 2) in_cell(1, n == 3 ? 3 : p+2);
    }
    for (n = 3; n <= 4; ++n) {
        uint32_t before0[RECORD/4], before1[RECORD/4], marks[8], cameras[4];
        setup(n); memcpy(before0, (void *)XBOX_PTR(REC0), RECORD); memcpy(before1, (void *)XBOX_PTR(REC1), RECORD);
        memcpy(marks, (void *)XBOX_PTR(MARKS), sizeof marks); memcpy(cameras, (void *)XBOX_PTR(R+0x54), sizeof cameras);
        sub_001155DD();
        assert(passes == 2 && second_camera == 102);
        assert(!memcmp(before0, (void *)XBOX_PTR(REC0), RECORD) && !memcmp(before1, (void *)XBOX_PTR(REC1), RECORD));
        assert(!memcmp(marks, (void *)XBOX_PTR(MARKS), sizeof marks) && !memcmp(cameras, (void *)XBOX_PTR(R+0x54), sizeof cameras));
    }
    for (i = 0; i < 3; ++i) {
        setup(3); s_two = 1; MEMF(GRECT) = -270; MEMF(GRECT+4) = -35;
        status[i](); assert(draws == 0 && g_esp == STACK + 4*(nargs[i]+1));
    }
    cars(); lamps(); audit();
    puts("PASS: split-screen offline contracts");
    return 0;
}



