/* Three and four players on one screen (Cruise and Checkpoint; the title stops at two).
 *
 * Three: player one has the whole top half, players two and three a quarter each below. Four: a quarter
 * each. Players past the second drive with the next connected controllers, in order. The title already
 * keeps four car and colour choices, names and Lua player slots; scripts/mm3_split_screen_seam.cmake
 * gives it four cameras and calls the functions here. */
#include "split_screen.h"
#include "mods.h"
#include "recomp_types.h"
#include "xbox_memory_layout.h"
#include <string.h>

#define RENDERER 0x003C5CDCu
#define INPUT 0x00431838u       /* +0x10/+0x14: the two players' controllers, +0x2C: controller objects */

extern void sub_001E44B6_original(void);
extern void sub_001F3163_original(void);
extern void sub_001A6CE3_original(void), sub_001A6875_original(void);
extern void sub_0011FE40_original(void), sub_0011D808_original(void), sub_0023F09B_original(void), sub_00069807_original(void);
extern void sub_000383AC(void), sub_000383BD(void);
extern void sub_001EB222(void), sub_001F3830(void), sub_001F47E4(void);

uint32_t mm3_split_count = 2, mm3_split_view, mm3_split_player;
static uint32_t s_pad[4];

static int connected(uint32_t pad)
{
    uint32_t a = g_eax, c = g_ecx, d = g_edx, on;
    g_eax = MEM32(INPUT + 0x2Cu + pad * 4u);
    PUSH32(g_esp, 0);
    sub_001F3830();
    on = g_eax & 0xFFu;
    g_eax = a; g_ecx = c; g_edx = d;
    return on != 0;
}

/* The HUD's record of each player: speed, gear, damage, heading, place. Every number, needle and map of
 * player one's HUD reads the first one, and the list of what is on the player's map is beside the players'. */
#define RECORD 0x44u
#define PLAYERS 0x00407D20u
#define MARKS (PLAYERS + 0x258u)
static struct { uint32_t record[RECORD / 4], marks[4]; } s_hud[4];

uint32_t mm3_split_cameras(void)
{
    uint32_t renderer = MEM32(RENDERER);
    return renderer && MEM32(renderer + 0x90u) == 1u ? MEM32(renderer + 0x50u) : 0;
}

uint32_t mm3_split_begin(uint32_t caller)
{
    uint32_t most = mm3_split_players(), pad, i;
    /* Starting the same race again keeps its cameras, so it keeps its players. */
    if (caller == 0x001E40BFu && mm3_split_cameras()) return mm3_split_count;
    mm3_split_count = 2;
    for (pad = 0; pad < 4 && mm3_split_count < most; ++pad)
        if (pad != MEM32(INPUT + 0x10u) && pad != MEM32(INPUT + 0x14u) && connected(pad))
            s_pad[mm3_split_count++] = pad;
    for (i = 2; i < 4; ++i) {                   /* the lists keep their memory from race to race */
        memset(s_hud[i].record, 0, RECORD);
        s_hud[i].record[0x34 / 4] = s_hud[i].record[0x38 / 4] = 0x3F000000u;   /* the map's scale: 0.5 */
        s_hud[i].record[0x40 / 4] = 1;
    }
    return mm3_split_count;
}

/* May this controller pause? The title compares it with player two's after player one's. */
uint32_t mm3_split_pause_pad(uint32_t pad)
{
    uint32_t i;
    for (i = 2; i < mm3_split_cameras(); ++i)
        if (pad == s_pad[i]) return pad;
    return MEM32(INPUT + 0x14u);
}

/* Quarters, but the first of three players has the width of the screen. */
static int half(void) { return mm3_split_count == 2 || (mm3_split_count == 3 && mm3_split_view == 0); }
float mm3_split_aspect(void) { return half() ? 2.0f : 1.0f; }
float mm3_split_fov(void) { return half() ? 0.5f : 1.0f; }

void mm3_split_rect(uint32_t out, uint32_t screen)
{
    uint32_t x = MEM32(screen), y = MEM32(screen + 4), w = MEM32(screen + 8), h = MEM32(screen + 12) / 2;
    uint32_t cell = mm3_split_count == 2 ? mm3_split_view * 2 :
                    mm3_split_count == 3 && mm3_split_view ? mm3_split_view + 1 : mm3_split_view;
    if (!half()) w /= 2;
    MEM32(out) = x + (cell & 1) * w;
    MEM32(out + 4) = y + (cell >> 1) * h;
    MEM32(out + 8) = w;
    MEM32(out + 12) = h;
}

/* The race's start puts each camera in its first state; the title names the two. */
void sub_001E44B6(void)
{
    uint32_t i;
    if (MEM32(0x00407C20u) == 1u)
        for (i = 2; i < mm3_split_count; ++i) {
            g_eax = MEM32(MEM32(RENDERER) + 0x54u + i * 4u);
            g_edx = 0;
            PUSH32(g_esp, 0);
            sub_001EB222();
        }
    sub_001E44B6_original();
}

/* Every frame the title hands the two players' controllers to their cameras. */
void sub_001F3163(void)
{
    uint32_t renderer, i;
    sub_001F3163_original();
    renderer = MEM32(RENDERER);
    if (!renderer || MEM32(renderer + 0x90u) != 1u) return;
    for (i = 2; i < MEM32(renderer + 0x50u); ++i) {
        uint32_t pad = MEM32(INPUT + 0x2Cu + s_pad[i] * 4u);
        MEM32(MEM32(renderer + 0x54u + i * 4u) + 0x1D4u) = pad;
        /* Only the two players' controllers get a driving layout (accelerator, brake...); without one
         * these get the layout of player one or two. */
        if (MEM8(pad + 0x8B8u) && !MEM32(pad + 0x200u)) {
            uint32_t edi = g_edi;
            g_eax = pad;
            g_edi = i & 1u;
            PUSH32(g_esp, 0);
            sub_001F47E4();
            g_edi = edi;
        }
    }
}
/* The table of hiding buildings: the title makes and ends the parts of its own two slots. */
static void slots(uint32_t table, void (*part)(void))
{
    uint32_t a = g_eax, c = g_ecx, d = g_edx, i;
    for (i = 2; i < 4; ++i) {
        g_ecx = table + 0x24u + MM3_SPLIT_SLOT(i);
        PUSH32(g_esp, 0);
        part();
    }
    g_eax = a; g_ecx = c; g_edx = d;
}

void sub_001A6CE3(void)
{
    uint32_t table = g_edi, count = MEM32(g_esp + 4u);
    sub_001A6CE3_original();
    if (count > 2) slots(table, sub_000383AC);
}

void sub_001A6875(void)
{
    if (MEM32(g_ecx + 0xD4u) > 2) slots(g_ecx, sub_000383BD);
    sub_001A6875_original();
}

/* Player three in player one's place or four in two's, and back (the same exchange again). */
static void exchange(uint32_t player)
{
    uint32_t renderer = MEM32(RENDERER), own = player & 1u, i, v;
    uint32_t record = MEM32(renderer + 0x78u + own * 4u), marks = MARKS + own * 16u;
#define EXCHANGE(a, b) (v = (a), (a) = (b), (b) = v)
    for (i = 0; i < RECORD; i += 4)
        if (i < 0x20u || i > 0x30u)             /* the city's edges are everybody's */
            EXCHANGE(MEM32(record + i), s_hud[player].record[i / 4]);
    for (i = 0; i < 4; ++i)
        EXCHANGE(MEM32(marks + i * 4u), s_hud[player].marks[i]);
    EXCHANGE(MEM32(renderer + 0x54u + own * 4u), MEM32(renderer + 0x54u + player * 4u));
#undef EXCHANGE
}

/* Each update fills the records: eax the HUD, then the time, the player and its camera. */
void sub_0011FE40(void)
{
    uint32_t player = MEM32(g_esp + 8u);
    if (player < 2) { sub_0011FE40_original(); return; }
    s_hud[player].record[0x3C / 4] = MEM32(MEM32(MEM32(RENDERER) + 0x78u + (player & 1u) * 4u) + 0x3Cu);   /* the car's dial */
    MEM32(g_esp + 8u) = player & 1u;
    exchange(player);
    sub_0011FE40_original();
    exchange(player);
}

/* While a piece is drawn smaller: by how much, and where its corner goes from and to, in pixels of 640x480. */
static float s_scale = 1.0f, s_from[2], s_to[2];

/* Packs a corner of anything flat for the screen: its place is on the stack. */
void sub_00069807(void)
{
    if (s_scale != 1.0f) {
        MEMF(g_esp + 4u) = s_to[0] + (MEMF(g_esp + 4u) - s_from[0]) * s_scale;
        MEMF(g_esp + 8u) = s_to[1] + (MEMF(g_esp + 8u) - s_from[1]) * s_scale;
    }
    sub_00069807_original();
}

/* Draw a piece of the HUD, a map or a speedometer, in each player's part of the screen: the title has player
 * one's in the top half and player two's in the bottom one, and counts rect from the middle of the screen. */
static void draw_piece(void (*draw)(void), uint32_t rect, int dial)
{
    /* Right and bottom edge of what is drawn, from the piece's corner; the map's left edge and the dial's right
     * one in the left and the right quarters. */
    static const float right = 145.0f, bottom[2] = {128.0f, 142.0f}, side[2][2] = {{20, 340}, {300, 620}};
    uint32_t cameras = mm3_split_cameras(), player;
    uint32_t a = g_eax, b = g_ebx, c = g_ecx, d = g_edx, esi = g_esi, edi = g_edi, ebp = g_ebp, seh = g_seh_ebp, esp = g_esp, args[6];
    if (cameras < 3) { draw(); return; }
    memcpy(args, (void *)XBOX_PTR(esp), sizeof args);
    for (player = MEMF(rect + 4u) > 0.0f; player < cameras; player += 2) {
        uint32_t cell = cameras == 3 && player ? player + 1 : player;
        g_eax = a; g_ebx = b; g_ecx = c; g_edx = d; g_esi = esi; g_edi = edi; g_ebp = ebp; g_seh_ebp = seh; g_esp = esp;
        memcpy((void *)XBOX_PTR(esp), args, sizeof args);
        if (cameras == 4 || player) {
            s_scale = 0.75f;
            s_from[0] = MEMF(rect) + 320.0f; s_from[1] = MEMF(rect + 4u) + 240.0f;
            s_to[0] = side[dial][cell & 1u] - (dial ? right * s_scale : 0.0f);
            s_to[1] = (cell > 1 ? 462.0f : 234.0f) - bottom[dial] * s_scale;
        }
        if (player > 1) exchange(player);
        draw();
        if (player > 1) exchange(player);
        s_scale = 1.0f;
    }
}

void sub_0011D808(void) { draw_piece(sub_0011D808_original, MEM32(g_esp + 16u), 0); }
void sub_0023F09B(void) { draw_piece(sub_0023F09B_original, MEM32(g_esp + 12u), 1); }
