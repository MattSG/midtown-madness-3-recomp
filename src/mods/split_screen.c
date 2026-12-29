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
extern void sub_00120855_original(void), sub_000C5D0D_original(void), sub_00102106_original(void);
extern void sub_001F34F7_original(void), sub_0011C368_original(void), sub_000C5C27(void);
extern void sub_001155DD_original(void), sub_00115015_original(void), sub_00115B9E_original(void), sub_00114DA0_original(void);
extern void sub_000383AC(void), sub_000383BD(void);
extern void sub_001EB222(void), sub_001F3830(void), sub_001F47E4(void);

uint32_t mm3_split_count = 2, mm3_split_view, mm3_split_player, mm3_split_updates;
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

/* Players three and four have the controllers left over by the title's two. */
static void find_players(void)
{
    uint32_t most = mm3_split_players(), pad;
    mm3_split_count = 2;
    for (pad = 0; pad < 4 && mm3_split_count < most; ++pad)
        if (pad != MEM32(INPUT + 0x10u) && pad != MEM32(INPUT + 0x14u) && connected(pad))
            s_pad[mm3_split_count++] = pad;
}

uint32_t mm3_split_begin(uint32_t caller)
{
    uint32_t i;
    /* Starting the same race again keeps its cameras, so it keeps its players. */
    if (caller == 0x001E40BFu && mm3_split_cameras()) return mm3_split_count;
    find_players();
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
    if (!mm3_split_view) ++mm3_split_updates;
    mm3_split_audit(mm3_split_view, mm3_split_count);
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

/* Choosing cars: after player two the title starts the race. Players three and four first get player two's
 * screens again, each answering to their own controller, and their choices wait here. */
#define PROFILE 0x003C5CB4u
static struct { uint32_t set, car, colour, gearbox, menu[5]; } s_choice[4];
static uint32_t s_chooser, s_list, s_menu;  /* the player choosing, counted from 0, if past two; the step from the list of cars; the menu */

/* Player two's place in the profile and, if given, in the menu: the car's number in the list, its name and
 * colours, and what the title last saw of the first two. */
static void swap_choice(uint32_t player, uint32_t menu)
{
    const uint32_t profile = MEM32(PROFILE), at[5] = {menu + 0x120u, menu + 0x128u, menu + 0x130u, 0x003B855Cu, 0x003B8564u};
    uint32_t i, v = MEM32(profile + 0xD0u);
    MEM32(profile + 0xD0u) = s_choice[player].car; s_choice[player].car = v;
    v = MEM32(profile + 0xD8u);
    MEM32(profile + 0xD8u) = s_choice[player].colour; s_choice[player].colour = v;
    v = MEM8(profile + 0xDDu);
    MEM8(profile + 0xDDu) = (uint8_t)s_choice[player].gearbox; s_choice[player].gearbox = v;
    for (i = 0; menu && i < 5; ++i) {
        v = MEM32(at[i]);
        MEM32(at[i]) = s_choice[player].menu[i]; s_choice[player].menu[i] = v;
    }
}

uint32_t mm3_split_choice(uint32_t player)
{
    if (player < 2) return player;
    if (!s_choice[player].set) return player & 1u;
    swap_choice(player, 0);
    return 1;
}

/* Player two's choice comes back to its place, and the menu is the title's again. */
static void end_choosing(uint32_t menu)
{
    if (!s_chooser) return;
    swap_choice(s_chooser, menu);
    s_chooser = 0;
}

/* The menu starts the race: ecx the menu. */
void sub_00120855(void)
{
    uint32_t menu = g_ecx, next = s_chooser ? s_chooser + 1u : 2u, lock;
    if (MEM32(INPUT + 0x14u) == 0xFFu || !s_list) { sub_00120855_original(); return; }  /* not split screen */
    if (!s_chooser) find_players();
    if (s_chooser) s_choice[s_chooser].set = 1;
    end_choosing(menu);                         /* s_choice[2] now holds player three's, and so on */
    if (next >= mm3_split_count) {
        g_ecx = menu;
        sub_00120855_original();
        return;
    }
    if (!s_choice[next].set) {                  /* the first time from what player two chose */
        const uint32_t profile = MEM32(PROFILE);
        s_choice[next].car = MEM32(profile + 0xD0u);
        s_choice[next].colour = MEM32(profile + 0xD8u);
        s_choice[next].gearbox = MEM8(profile + 0xDDu);
        s_choice[next].menu[0] = MEM32(menu + 0x120u);
        s_choice[next].menu[1] = MEM32(menu + 0x128u);
        s_choice[next].menu[2] = MEM32(menu + 0x130u);
        s_choice[next].menu[3] = MEM32(0x003B855Cu);
        s_choice[next].menu[4] = MEM32(0x003B8564u);
    }
    swap_choice(next, menu);
    s_chooser = next;
    s_menu = menu;
    lock = MEM32(menu + 0x1Cu);                 /* the menu listens to the second player only */
    MEM8(lock + 0x10u) = 1;
    MEM32(lock + 0x14u) = 2;
    g_ecx = s_list;                             /* back to the list of cars */
    PUSH32(g_esp, 0); PUSH32(g_esp, 0); PUSH32(g_esp, 0); PUSH32(g_esp, 0);
    PUSH32(g_esp, 0);
    sub_000C5C27();
    SET_LO8(g_eax, 1);
    g_esp += 4;
}

/* A menu opens a screen over another; the step back undoes the same fields. */
void sub_000C5D0D(void) { s_list = g_ecx; sub_000C5D0D_original(); }

/* A screen of cars opens for player one (1) or two (2): the choosing starts anew. */
void sub_00102106(void)
{
    if (s_chooser) {
        uint32_t c = g_ecx;
        end_choosing(MEM32(g_esp + 4u));
        g_ecx = c;
    }
    sub_00102106_original();
}

/* A controller that is not player one's speaks for player two (ecx the controller). Stepping back from the list
 * of cars leads to player one's, and nobody has a controller until they press a button there. */
void sub_001F34F7(void)
{
    if (s_chooser && MEM32(INPUT + 0x10u) == 0xFFu) end_choosing(s_menu);
    if (s_chooser && connected(s_pad[s_chooser]) && MEM32(g_ecx + 0x8BCu) != s_pad[s_chooser]) {
        SET_LO8(g_eax, 0);
        g_esp += 8u;
        return;
    }
    sub_001F34F7_original();
}

/* A text with numbers in it, such as "Player 2" over the list of cars: +0x1C the first number. */
void sub_0011C368(void)
{
    uint32_t number = s_chooser ? MEM32(g_ecx + 0x1Cu) : 0;
    if (!number || MEM32(number) != 0x00372308u || MEM32(number + 8u) != 2u) { sub_0011C368_original(); return; }
    MEM32(number + 8u) = s_chooser + 1u;
    sub_0011C368_original();
    MEM32(number + 8u) = 2;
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

/* A camera inside a car hides the car, for its own view only: bit 1 of the car's word, and of two words in each of
 * its parts, the second of which the title takes for every view but the first. ecx the part or car. */
extern void sub_000DEA67_original(void), sub_000DE5BC_original(void), sub_000DE5A8_original(void), sub_000DFE41_original(void);

static void put(uint32_t word, uint32_t bit, uint32_t on) { MEM32(word) = on ? MEM32(word) | bit : MEM32(word) & ~bit; }

/* Hide a part and those under it: hide, view. */
void sub_000DEA67(void)
{
    uint32_t part = g_ecx, hide = MEM8(g_esp + 4u), view = MEM32(g_esp + 8u), second = MEM32(part + 0x38u);
    sub_000DEA67_original();
    if (view < 2 || second & 4u) return;        /* 4: always hidden, and left alone */
    put(part + 0x38u, 1, second & 1u);
    put(part + 0x34u + (view & 1u) * 4u, MM3_SPLIT_BIT(1, view), hide);
}

/* Is a part hidden from this view? */
void sub_000DE5BC(void)
{
    uint32_t view = MEM32(g_esp + 4u);
    if (view < 2) { sub_000DE5BC_original(); return; }
    g_eax = (MEM32(g_ecx + 0x34u + (view & 1u) * 4u) & MM3_SPLIT_BIT(1, view)) != 0;
    g_esp += 8u;
}

/* Is the car of a part out of this view's sight? */
void sub_000DE5A8(void)
{
    uint32_t view = MEM32(g_esp + 4u);
    if (view < 2) { sub_000DE5A8_original(); return; }
    g_eax = MEM32(MM3_SPLIT_CAR(MEM32(g_ecx + 4u), view)) & MM3_SPLIT_BIT(2, view) ? 2u : 0u;
    g_esp += 8u;
}

/* Hide a car: hide, view. */
void sub_000DFE41(void)
{
    uint32_t car = g_ecx, hide = MEM8(g_esp + 4u), view = MEM32(g_esp + 8u), past = car + 0x11Cu + view * 4u, was;
    if (view < 2) { sub_000DFE41_original(); return; }
    was = MEM32(past);
    sub_000DFE41_original();
    MEM32(past) = was;
    put(MM3_SPLIT_CAR(car, view), MM3_SPLIT_BIT(1, view), hide);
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

/* Checkpoint's clock, places and counter: one node draws them for the title's two players, so it draws once for
 * each two. ecx the node, five arguments. */
static uint32_t s_two;                  /* the two being drawn, counted from 0 */
void sub_001155DD(void)
{
    uint32_t cameras = mm3_split_cameras(), c = g_ecx, esp = g_esp, args[6], i;
    memcpy(args, (void *)XBOX_PTR(esp), sizeof args);
    sub_001155DD_original();
    if (cameras < 3) return;
    for (i = 2; i < cameras; ++i) exchange(i);
    memcpy((void *)XBOX_PTR(esp), args, sizeof args);
    g_ecx = c; g_esp = esp;
    s_two = 1;
    sub_001155DD_original();
    s_two = 0;
    for (i = 2; i < cameras; ++i) exchange(i);
}

/* One of its pieces, with its place from the middle of the screen in the fourth of count arguments. The title
 * keeps them at the left and the right edge, player two's 204 below player one's. */
static void status_piece(void (*draw)(void), uint32_t count)
{
    uint32_t cameras = mm3_split_cameras(), rect = MEM32(g_esp + 16u), player, cell;
    float x, y;
    if (cameras < 3) { draw(); return; }
    x = MEMF(rect) + 320.0f; y = MEMF(rect + 4u) + 240.0f;
    player = s_two * 2u + (y > 204.0f);
    if (player >= cameras) { g_esp += 4u + count * 4u; return; }
    cell = cameras == 3 && player ? player + 1 : player;
    if (cameras == 4 || player) {
        s_scale = 0.75f;
        s_from[0] = x > 320.0f ? 590.0f : 50.0f;
        s_to[0] = (x > 320.0f ? 300.0f : 20.0f) + (cell & 1u) * 320.0f;
        s_from[1] = player & 1u ? 204.0f : 0.0f;
        s_to[1] = cell > 1 ? 240.0f : 0.0f;
    }
    draw();
    s_scale = 1.0f;
}

void sub_00115015(void) { status_piece(sub_00115015_original, 9); }
void sub_00115B9E(void) { status_piece(sub_00115B9E_original, 7); }
void sub_00114DA0(void) { status_piece(sub_00114DA0_original, 6); }
