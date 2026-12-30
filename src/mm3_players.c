/* More than eight players in a linked game.
 *
 * The game keeps a session's players in lists. Eight is written in only two
 * kinds of place: the Host Setup screen's PLAYERS option (menu data) and the
 * race scripts, which also have eight places to start from. Both are changed
 * as they load, only while players are linked; no game file is touched. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include "../tools/xboxrecomp/src/platform/win32_compat.h"
#endif
#include "recomp_types.h"
#include "xbox_memory_layout.h"
#include "mm3_live_state.h"
#include "mm3_players.h"
#include "mods/split_screen.h"

#define STR_(x) #x
#define STR(x)  STR_(x)

extern void sub_00170EE2(void);         /* malloc: eax bytes -> eax */
extern void sub_00170ED1(void);         /* free(pointer), cdecl */
extern void sub_0010B20D_original(void);
extern void sub_0010AAFE_original(void);
extern void sub_001216FC_original(void);
extern void sub_00124270_original(void);
extern void sub_001217A5_original(void);

/* Where a menu number is kept: a variable (+8 points at it) or a constant. */
static uint32_t menu_number(uint32_t object, uint32_t kind)
{
    if (!object || !xbox_GuestMapped(object, 12) || MEM32(object) != kind) return 0;
    object = kind == 0x372278u ? MEM32(object + 8) : object + 8;
    return xbox_GuestMapped(object, 4) ? object : 0;
}

/* Added to logic_general.lua, whose playerId names eight players and says -1 to
 * the rest: no team, no score, and the race would not end. */
static const char k_ids[] =
"\n"
"mm3_player_id = playerId\n"
"function playerId(player)\n"
"  local id = mm3_player_id(player)\n"
"  if id == -1 and strsub(player, 0, 6) == \"Human-\" then return strsub(player, 6) + 1 end\n"
"  return id\n"
"end\n";

/* MM3_TEST_PLAYERS=<n>, on the host: n more players without a console behind
 * them, to fill a race on one PC (tools/game_test/many_players.py). They are
 * made as split screen makes its own, with no connection, so joiners get their
 * cars from the host like any other. They roll to and fro where they start. */
#define MAX_STANDINS (LIVE_ROOM - 1)
static uint32_t s_standin[MAX_STANDINS];
static int s_standins;

static int standins_wanted(void)
{
    static int n = -1;
    if (n < 0) {
        const char *e = getenv("MM3_TEST_PLAYERS");
        n = e ? atoi(e) : 0;
        n = n < 0 ? 0 : n > MAX_STANDINS ? MAX_STANDINS : n;
    }
    return n;
}

/* Lets a PLAYERS option of a linked game go past eight. Where its number is, or 0
 * if the button is another one. */
static uint32_t raise_players_option(uint32_t button)
{
    uint32_t profile, variable, most;
    if (!xbox_GuestMapped(0x3C5CB4u, 4) || !(profile = MEM32(0x3C5CB4u))) return 0;
    variable = menu_number(MEM32(button + 0x64), 0x372278u);
    most = menu_number(MEM32(button + 0x70), 0x372308u);
    if (!most || variable != profile + 0x18 + 0x154) return 0;               /* the profile's PLAYERS */
    if (MEM32(most) == 8) {
        if (mm3_live_linked()) MEM32(most) = LIVE_ROOM;
        if (mm3_live_linked() && standins_wanted()) MEM32(variable) = LIVE_ROOM;
        if (!mm3_live_linked() && MEM32(variable) > 8) MEM32(variable) = 8;  /* saved by a linked game */
    }
    return variable;
}

/* Every frame of an option button, in the host's setup and in the lobby: +64
 * variable, +68 step, +70 most. Loading is too early, those are other nodes
 * filled in later. */
void sub_0010B20D(void)
{
    raise_players_option(g_ecx);
    sub_0010B20D_original();
}

/* A press on one, [ESP+8] is 1 for less. Past eight it goes by eights. */
void sub_0010AAFE(void)
{
    uint32_t variable = raise_players_option(g_ecx), step = 0, was = 0;
    if (variable && (step = menu_number(MEM32(g_ecx + 0x68), 0x372308u))) {
        was = MEM32(step);
        MEM32(step) = live_players_step(MEM32(variable), MEM8(g_esp + 8));
    }
    sub_0010AAFE_original();
    if (step) MEM32(step) = was;
}

/* Added to logic_multi_general.lua (Lua 4). Everyone past the eighth starts in
 * a row behind one of the game's own places, clear of the cars already there. */
static const char k_places[] =
"\n"
"for i = 9, " STR(LIVE_ROOM) ", 1 do\n"
"  player_in_team[i] = -1  players_in_team[i] = 0  team_score[i] = 0  player_is_active[i] = 0\n"
"end\n"
"function mm3_sin(a)\n"
"  while a > 3.14159265 do a = a - 6.2831853 end\n"
"  local s = a * a\n"
"  return a * (1 - s / 6 * (1 - s / 20 * (1 - s / 42 * (1 - s / 72 * (1 - s / 110)))))\n"
"end\n"
"function mm3_clear(x, z)\n"
"  for i = 1, " STR(LIVE_ROOM) ", 1 do\n"
"    if player_is_active[i] > 0 then\n"
"      local car = playerGetCar(lobbyGetPlayerName(i))\n"
"      if car ~= \"\" then\n"
"        local dx = objectGetCurrentPos(car, 1) - x\n"
"        local dz = objectGetCurrentPos(car, 3) - z\n"
"        if dx * dx + dz * dz < 30 then return 0 end\n"
"      end\n"
"    end\n"
"  end\n"
"  return 1\n"
"end\n"
"mm3_connected = generalOnPlayerConnected\n"
"function generalOnPlayerConnected(ply_id)\n"
"  if ply_id < 9 then return mm3_connected(ply_id) end\n"
"  local first, random = spawn_location[1], spawn_random\n"
"  local found = 0\n"
"  for row = 1, 12, 1 do\n"
"    for i = 1, 8, 1 do\n"
"      local p = spawn_location[i]\n"
"      local x = p[1] + 8 * row * mm3_sin(p[4])\n"
"      local z = p[3] + 8 * row * mm3_sin(p[4] + 1.57079633)\n"
"      if found == 0 and mm3_clear(x, z) == 1 then\n"
"        found = {x, p[2] + 0.5, z, p[4];}\n"
"      end\n"
"    end\n"
"    if found ~= 0 then break end\n"
"  end\n"
"  if found ~= 0 then spawn_location[1] = found end\n"
"  spawn_random = 0\n"
"  mm3_connected(ply_id)\n"
"  spawn_location[1] = first\n"
"  spawn_random = random\n"
"end\n";

/* Bits a player's number and place take in the game's messages
 * (scripts/mm3_player_bits_seam.cmake). 4 is what a console sends. */
uint32_t mm3_player_bits(void)
{
    return mm3_live_linked() ? 7 : 4;
}

static uint32_t guest_malloc(uint32_t bytes)
{
    uint32_t ecx = g_ecx, edx = g_edx, eax = g_eax, at;
    g_eax = bytes;
    PUSH32(g_esp, 0);
    sub_00170EE2();
    at = g_eax;
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
    return at;
}

/* The bitmap of used player numbers, at +3A4 of the list: +4 the bytes, +C how
 * many. The game's own two are 16 numbers; a linked game gets 128. */
static void raise_numbers(uint32_t map)
{
    uint32_t old = MEM32(map + 4), bytes = MEM32(map + 0xC), bigger;
    if (!mm3_live_linked() || bytes >= 16 || !(bigger = guest_malloc(16))) return;
    memset((void *)XBOX_PTR(bigger), 0, 16);
    memcpy((void *)XBOX_PTR(bigger), (void *)XBOX_PTR(old), bytes);
    MEM32(map + 4) = bigger;        /* the old bytes are lost, once a run */
    MEM32(map + 0xC) = 16;
}

/* A joiner marks the numbers the host tells it, used and free again, in its own bitmap. */
extern void sub_001F734A_original(void), sub_001F735E_original(void);
void sub_001F734A(void)
{
    raise_numbers(0x407D38u + 0x3A4);
    sub_001F734A_original();
}

void sub_001F735E(void)
{
    raise_numbers(0x407D38u + 0x3A4);
    sub_001F735E_original();
}

/* Adds a player object: ECX the list, (connection, split-screen view or -1).
 * The game does not check that a number is left. */
extern void sub_00202777_original(void);
void sub_00202777(void)
{
    raise_numbers(g_ecx + 0x3A4);
    uint32_t bits = MEM32(g_ecx + 0x3A8), bytes = MEM32(g_ecx + 0x3B0), i;
    int standin = standins_wanted() && !MEM32(g_esp + 4) && MEM32(g_esp + 8) == 0xFFFFFFFFu;
    for (i = 0; i < bytes && MEM8(bits + i) == 0xFF; i++) {}
    if (i == bytes) {
        fprintf(stderr, "[MM3_PLAYERS] no player number left of %u\n", bytes * 8);
        fflush(stderr);
        g_eax = 0;
        g_esp += 12;
        return;
    }
    sub_00202777_original();
    if (!standin || !g_eax || s_standins == MAX_STANDINS) return;
    /* +1D4: the connection, FF none. A joiner lets the host's connection move
     * the player with none, the host's own; the stand-ins must not claim that. */
    MEM8(g_eax + 0x1D4) = (uint8_t)(0x80 + s_standins);
    s_standin[s_standins++] = g_eax;
    fprintf(stderr, "[MM3_PLAYERS] stand-in %d is player %u of %u\n", s_standins, MEM8(g_eax + 0x149), bytes * 8);
    fflush(stderr);
}

/* A race's players get their cars: the host's own (ESI the player, one
 * argument), then one per console. A stand-in has no console, so it is asked for here. */
extern void sub_00184593_original(void);
extern void sub_001FB5A2(void);
void sub_00184593(void)
{
    uint32_t handler = MEM32(g_ebx + 0xAA4), esi = g_esi;
    sub_00184593_original();
    for (int i = 0; i < s_standins; i++) {
        g_esi = s_standin[i];
        PUSH32(g_esp, handler);
        PUSH32(g_esp, 0);
        sub_001FB5A2();
    }
    g_esi = esi;
}

/* A message for a player (EAX, five arguments) with no connection is for this
 * screen; for each stand-in it would show once more. */
extern void sub_00200ACC_original(void);
void sub_00200ACC(void)
{
    for (int i = 0; i < s_standins; i++)
        if (s_standin[i] == g_eax) {
            g_eax = 1;
            g_esp += 24;
            return;
        }
    sub_00200ACC_original();
}

/* +380 of the list is a ring of its players: +8 of a link the player. */
static uint32_t player_after(uint32_t *link)
{
    uint32_t ring = MEM32(0x407D38u + 0x380), at;
    if (!xbox_GuestMapped(ring, 12)) return 0;
    *link = MEM32(*link ? *link : ring);
    if (*link == ring || !xbox_GuestMapped(*link, 12) || !xbox_GuestMapped(at = MEM32(*link + 8), 0x240)) return 0;
    return at;
}

/* The number is the same on every console, unlike an address. +24 of a player
 * is the vehicle, whose +74 is the updated player object. */
uint32_t mm3_players_number(uint32_t player)
{
    uint32_t link = 0, at;
    while ((at = player_after(&link)))
        if (xbox_GuestMapped(MEM32(at + 0x24), 0x78) && MEM32(MEM32(at + 0x24) + 0x74) == player)
            return MEM8(at + 0x149);
    return 0;
}

/* The network library's settings are read: ECX the library, whose +E is how
 * many consoles it will hold a link to. The game has 32; the next could not join. */
extern void sub_002B2320_original(void);
void sub_002B2320(void)
{
    uint32_t library = g_ecx;
    sub_002B2320_original();
    if (mm3_live_linked() && MEM8(library + 0xE) < LIVE_ROOM) MEM8(library + 0xE) = LIVE_ROOM;
}

/* Many players at once, and a car (+EC its player's number) can reach a joiner
 * before its player does. The game would give it to player 0, a null pointer
 * (scripts/mm3_early_car_seam.cmake); it waits here instead. */
static struct { uint32_t car, kind, number; } s_early[LIVE_ROOM];

void mm3_players_early_car(uint32_t car)
{
    int free = -1;
    for (int i = 0; i < LIVE_ROOM; i++) {
        if (s_early[i].car == car) s_early[i].car = 0;
        if (!s_early[i].car) free = i;
    }
    if (free < 0) return;
    s_early[free].car = car;
    s_early[free].kind = MEM32(car);
    s_early[free].number = MEM32(car + 0xEC);
}

extern void sub_001827C2(void);         /* a player gets a car: ECX the player, (car) */
static void give_early_cars(void)
{
    for (int i = 0; i < LIVE_ROOM; i++) {
        uint32_t car = s_early[i].car, number = s_early[i].number, link = 0, at;
        if (!car) continue;
        if (!xbox_GuestMapped(car, 0xF0) || MEM32(car) != s_early[i].kind || MEM32(car + 0xEC) != number) {
            s_early[i].car = 0;         /* gone meanwhile, or another player's */
            continue;
        }
        while ((at = player_after(&link)) && MEM8(at + 0x149) != number) {}
        if (!at) continue;
        s_early[i].car = 0;
        uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
        g_ecx = at;
        PUSH32(g_esp, car);
        PUSH32(g_esp, 0);
        sub_001827C2();
        g_eax = eax;
        g_ecx = ecx;
        g_edx = edx;
    }
}

/* A stand-in's car: +24 the vehicle, whose +74 is the updated player object;
 * then as teleport.c finds a body. Body +20 is its speed, +BC its heading. */
void mm3_players_move(uint32_t player)
{
    give_early_cars();
    for (int i = 0; i < s_standins; i++) {
        uint32_t at = s_standin[i];
        if (!xbox_GuestMapped(at, 0x240) || !xbox_GuestMapped(at = MEM32(at + 0x24), 0x78) ||
            MEM32(at + 0x74) != player || !xbox_GuestMapped(player, 0x7A0) ||
            !xbox_GuestMapped(at = MEM32(player + 0x19C), 0x2C) || !xbox_GuestMapped(at = MEM32(at + 8), 0x48) ||
            !xbox_GuestMapped(at = MEM32(at + 0x3C), 8) || !xbox_GuestMapped(at = MEM32(at + 4), 0x1C4))
            continue;
        float speed = 6.0f * sinf((float)(GetTickCount() % 6283u) / 1000.0f + (float)i);
        MEMF(at + 0x20) = speed * MEMF(at + 0xBC);
        MEMF(at + 0x28) = speed * MEMF(at + 0xC4);
        return;
    }
}

/* The players on screen, in a race (sub_00115B9E, 18 units a row) and after it
 * (sub_00241E8F, 32 a row): the list at 431500, +4 to +8 pointers to its rows.
 * A row's +3: this player's own, +4: a team's. The game shows every row, which
 * runs over the map and off the screen; shown one after another it need not. */
#define PLAYER_LIST 0x431500u
static void with_list(void (*draw)(void), int max, int pages)
{
    static uint32_t rows, since, last, scratch;
    uint32_t from = MEM32(PLAYER_LIST + 4), to = MEM32(PLAYER_LIST + 8), now = GetTickCount();
    int n = (int)(to - from) / 4, show[256], count;
    uint8_t row[256];
    if (n <= max || n > 256 || mm3_split_cameras() || !xbox_GuestMapped(from, (uint32_t)n * 4) ||
        !(scratch ? scratch : (scratch = guest_malloc(256 * 4)))) {
        draw();
        return;
    }
    for (int i = 0; i < n; i++) {
        uint32_t at = MEM32(from + (uint32_t)i * 4);
        row[i] = !at ? 0 : (uint8_t)((MEM8(at + 4) ? LIST_TEAM : 0) | (MEM8(at + 3) ? LIST_ME : 0));
    }
    if (pages) {                            /* from the first page each time the screen opens */
        if (now - last > 1000 || rows != (uint32_t)n) since = now;
        last = now;
        rows = (uint32_t)n;
    }
    count = live_list(row, n, max, pages ? (int)((now - since) / 4000) : -1, show);
    for (int i = 0; i < count; i++) MEM32(scratch + (uint32_t)i * 4) = MEM32(from + (uint32_t)show[i] * 4);
    MEM32(PLAYER_LIST + 4) = scratch;
    MEM32(PLAYER_LIST + 8) = scratch + (uint32_t)count * 4;
    draw();
    MEM32(PLAYER_LIST + 4) = from;
    MEM32(PLAYER_LIST + 8) = to;
}

extern void sub_00115B9E_original(void), sub_00241E8F_original(void);
void mm3_players_race_list(void) { with_list(sub_00115B9E_original, 13, 0); }   /* down to the map; mods/split_screen.c */
void sub_00241E8F(void) { with_list(sub_00241E8F_original, 10, 1); }

/* Before a race the screen is black until the city around the start has been read
 * from disk: (game, ask for more now), AL 1 and the game's +C0 cleared when it has.
 * The game looks once a tick, and only a moment with nothing being read passes, which
 * left 1 to 6 seconds of black; most of each tick is free for it. That is the ground only: the walls get half a second more. */
extern void sub_0020894C_original(void);
extern void sub_0016E884(void);
void sub_0020894C(void)
{
    static uint32_t ready, last;
    uint32_t esp = g_esp, game = MEM32(esp + 4), ask = MEM32(esp + 8), end = GetTickCount() + 24;
    uint32_t ebx = g_ebx, session = MEM32(0x3C5CDC), started = MEM8(session + 0x72);
    sub_0020894C_original();
    if (ask) return;
    if (GetTickCount() - last > 1000) ready = 0; /* another race */
    for (;;) {
        last = GetTickCount();
        /* It also fails while anything at all is being read, so the first time counts. */
        if (!ready && (g_eax & 0xFF)) ready = last | 1;
        if (ready && last - ready > 500 && last - ready < 0x80000000u) {
            ready = 0;
            MEM8(game + 0xC0) = 0;
            if (MEM8(game + 0x38A)) MEM8(session + 0x72) = 1;
            g_eax = 1;
            return;
        }
        if ((int32_t)(end - GetTickCount()) <= 0) break;
        Sleep(1);
        /* The city's own step (positions, count, seconds), called as the check calls it:
         * the city is at ebp-14 and the positions at ebp-38 of its frame, ebp being esp-4. */
        g_ebx = MEM32(esp - 0x18);
        g_esp = esp - 0x40;
        for (uint32_t i = 0; i < MEM32(session + 0x50) && i < 2; i++)
            for (uint32_t k = 0; k < 12; k += 4)
                MEM32(esp - 0x3C + i * 12 + k) = MEM32(MEM32(session + 0x54 + i * 4) + 0x34 + k);
        PUSH32(g_esp, MEM32(0x384D04));
        PUSH32(g_esp, MEM32(session + 0x50));
        PUSH32(g_esp, esp - 0x3C);
        PUSH32(g_esp, 0x002089FCu);
        sub_0016E884();
        g_ebx = ebx;
        g_esp = esp;
        MEM32(esp + 4) = game;
        MEM32(esp + 8) = 0;
        sub_0020894C_original();
    }
    /* Not yet: undo what the check did on finding the ground. */
    MEM8(game + 0xC0) = 1;
    MEM8(session + 0x72) = (uint8_t)started;
    g_eax = 0;
}

/* The names over cars: 407DE8 to 407DEC, 38 bytes each. +0 the distance, +4 and
 * +8 where on screen, +24 the name's length, +30 how much of a symbol to show (who
 * has the rabbit, and stays), +34 whose (DE: not a car), +35 what to show: 1 the
 * name, 2 the arrow. With more than the disc's eight players only the nearest have any. */
extern void sub_001093BB_original(void);
void sub_001093BB(void)
{
    static LiveTag tag[256];
    uint8_t flags[256];
    uint32_t at = MEM32(0x407DE8u), n = (MEM32(0x407DECu) - at) / 0x38u;
    uint32_t link = 0, players = 0;
    while (players < 9 && player_after(&link)) players++;
    int crowd = players > 8 && n <= 256;
    if (crowd) {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t car = at + i * 0x38u;
            tag[i] = (LiveTag){MEMF(car), MEMF(car + 4), MEMF(car + 8), (int)MEM32(car + 0x24), 0};
        }
        live_tags(tag, (int)n);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t car = at + i * 0x38u;
            flags[i] = MEM8(car + 0x35);
            if (tag[i].hide && MEM8(car + 0x34) != 0xDE && !(MEMF(car + 0x30) > 0)) MEM8(car + 0x35) = 0;
        }
    }
    sub_001093BB_original();
    if (crowd) for (uint32_t i = 0; i < n; i++) MEM8(at + i * 0x38u + 0x35) = flags[i];
}

/* A colour (ECX) for the list, the map and the names: 0 to 7 a player's, 8 and 9
 * a team's, the rest grey. Past those the players' come round again. */
extern void sub_002414D8_original(void);
void sub_002414D8(void)
{
    if (g_ecx >= 10 && g_ecx < LIVE_ROOM) g_ecx %= 8;
    sub_002414D8_original();
}

static int contains(const char *text, uint32_t length, const char *word)
{
    uint32_t n = (uint32_t)strlen(word);
    for (uint32_t i = 0; i + n <= length; i++)
        if (!memcmp(text + i, word, n)) return 1;
    return 0;
}

static void swap_same_length(char *text, uint32_t length, const char *from, const char *to)
{
    uint32_t n = (uint32_t)strlen(from);
    for (uint32_t i = 0; i + n <= length; i++)
        if (!memcmp(text + i, from, n)) memcpy(text + i, to, n);
}

/* Lua's errormessage(ECX state, EDX text). The game keeps script errors to
 * itself, and the race then goes on without whatever the script was doing. */
extern void sub_00088ADE_original(void);
void sub_00088ADE(void)
{
    static int said;
    if (said < 20 && xbox_GuestMapped(g_edx, 200)) {
        fprintf(stderr, "[MM3_SCRIPT] error: %.200s\n", (const char *)XBOX_PTR(g_edx));
        fflush(stderr);
        said++;
    }
    sub_00088ADE_original();
}

/* Around lua_dobuffer (gameplay_fixes.c): ECX state, EDX text, [ESP+4] length. */
void mm3_players_script(void (*run)(void))
{
    char k_general[sizeof k_places + 320];
    uint32_t length = MEM32(g_esp + 4), extra, bigger;
    char *text;
    if (!mm3_live_linked() || !length || length > 1024 * 1024 || !xbox_GuestMapped(g_edx, length)) {
        run();
        return;
    }
    text = (char *)XBOX_PTR(g_edx);
    if (contains(text, length, "player_is_active[") || contains(text, length, "player_in_race[")) {
        swap_same_length(text, length, "1, 8, 1 do", "1," STR(LIVE_ROOM) ", 1 do");
        if (standins_wanted())              /* a test's race is over soon */
            swap_same_length(text, length, "60 * menuGetTimeLimit()", "25                     ");
        swap_same_length(text, length, "rand(8) + 1", "rand(" STR(LIVE_ROOM) ") +1");
    }
    int general = contains(text, length, "function generalOnPlayerConnected(");
    if (!general && !contains(text, length, "function playerId(")) {
        run();
        return;
    }
    extra = (uint32_t)snprintf(k_general, sizeof k_general, "%s", general ? k_places : k_ids);
    uint32_t link = 0, at;
    while (general && (at = player_after(&link)) && at != s_standin[0]) {}
    if (general && standins_wanted() && !at) {                /* here the race's players exist, their cars not yet */
        s_standins = 0;
        extra += (uint32_t)snprintf(k_general + extra, sizeof k_general - extra,
            /* sounds for a player without a console would all play here, more than the host has room for */
            "function mm3_none() end\n"
            "soundAddSongPlayer = mm3_none  soundPlayMusicPlayer = mm3_none\n"
            "for i = 1, %d, 1 do\n  lobbyPlayerAdd(\"Test \" .. i, lobbyGetModelId(1), lobbyGetColor(1), 0, 0)\nend\n",
            standins_wanted());
    }
    uint32_t ecx = g_ecx, edx = g_edx;
    g_eax = length + extra;
    PUSH32(g_esp, 0);
    sub_00170EE2();
    bigger = g_eax;
    g_ecx = ecx;
    g_edx = edx;
    if (!bigger) {
        run();
        return;
    }
    memcpy((char *)XBOX_PTR(bigger), text, length);
    memcpy((char *)XBOX_PTR(bigger) + length, k_general, extra);
    MEM32(g_esp + 4) = length + extra;
    g_edx = bigger;
    run();
    uint32_t eax = g_eax;                   /* the script's text is not kept */
    ecx = g_ecx;
    edx = g_edx;
    PUSH32(g_esp, bigger);
    PUSH32(g_esp, 0);
    sub_00170ED1();
    g_esp += 4;
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
}

/* System Link shows the profile's name, which the game makes up ("Player1").
 * While one of the game's functions reads it, the name from the launcher
 * stands in its place: a wide string, +4 the text or a pointer, +14 length,
 * +18 room. The profile itself keeps its name, saves are filed under it. */
static void with_name(void (*run)(void), uint32_t string, int only_if_profile_name)
{
    static uint32_t text;
    uint32_t keep[7], profile, i, length;
    const char *name = mm3_live_name();
    if (!name || !xbox_GuestMapped(0x3C5CB4u, 4) || !(profile = MEM32(0x3C5CB4u))) {
        run();
        return;
    }
    if (!text) {
        uint32_t ecx = g_ecx, edx = g_edx, eax = g_eax;
        g_eax = 64;
        PUSH32(g_esp, 0);
        sub_00170EE2();
        text = g_eax;
        g_eax = eax;
        g_ecx = ecx;
        g_edx = edx;
    }
    if (only_if_profile_name) {             /* a host name typed earlier stays */
        uint32_t a = profile + 0x24, b = profile + string;
        length = MEM32(a + 0x14);
        uint32_t ta = MEM32(a + 0x18) < 8 ? a + 4 : MEM32(a + 4), tb = MEM32(b + 0x18) < 8 ? b + 4 : MEM32(b + 4);
        for (i = 0; i < length && length == MEM32(b + 0x14) && MEM16(ta + i * 2) == MEM16(tb + i * 2); i++) {}
        if (i != length || length != MEM32(b + 0x14)) name = NULL;
    }
    if (!text || !name) {
        run();
        return;
    }
    string += profile;
    for (i = 0; i < 7; i++) keep[i] = MEM32(string + i * 4);
    length = (uint32_t)strlen(name);
    for (i = 0; i <= length; i++) MEM16(text + i * 2) = (uint8_t)name[i];
    MEM32(string + 4) = text;
    MEM32(string + 0x14) = length;
    MEM32(string + 0x18) = 31;
    run();
    for (i = 0; i < 7; i++) MEM32(string + i * 4) = keep[i];
}

void sub_001216FC(void) { with_name(sub_001216FC_original, 0x24, 0); }  /* this player's name, hosting */
void sub_00124270(void) { with_name(sub_00124270_original, 0x24, 0); }  /* joining a System Link host */
void sub_001217A5(void) { with_name(sub_001217A5_original, 0x5C, 1); }  /* the host name keyboard's first text */
