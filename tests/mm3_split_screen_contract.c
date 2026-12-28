#include <assert.h>
#include <stdio.h>
#include "../src/mods/split_screen.c"

ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp;
static unsigned char memory[0x500000];
enum { R = 0x10000, REC0 = 0x11000, REC1 = 0x12000, STACK = 0x13000, GRECT = 0x14000, GSCREEN = 0x15000, GOUT = 0x16000 };
static float xs[4], ys[4];
static unsigned draws, passes;
static uint32_t second_camera, piece_rect;

uint32_t mm3_split_players(void) { return 4; }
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
    puts("PASS: split-screen offline contracts");
    return 0;
}



