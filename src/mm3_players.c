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

#define STR_(x) #x
#define STR(x)  STR_(x)

extern void sub_00170EE2(void);         /* malloc: eax bytes -> eax */
extern void sub_00170ED1(void);         /* free(pointer), cdecl */
extern void sub_0010B30F_original(void);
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

static void raise_players_option(uint32_t button)
{
    uint32_t profile, variable, most;
    if (!xbox_GuestMapped(0x3C5CB4u, 4) || !(profile = MEM32(0x3C5CB4u))) return;
    variable = menu_number(MEM32(button + 0x64), 0x372278u);
    most = menu_number(MEM32(button + 0x70), 0x372308u);
    if (!most || MEM32(most) != 8 || variable != profile + 0x18 + 0x154) return;    /* the profile's PLAYERS */
    if (mm3_live_linked()) MEM32(most) = LIVE_ROOM;
    else if (MEM32(variable) > 8) MEM32(variable) = 8;      /* saved by a linked game */
}

/* An option button draws itself: +64 variable, +70 most. Loading is
 * too early, those are other nodes filled in later. */
void sub_0010B30F(void)
{
    raise_players_option(g_ecx);
    sub_0010B30F_original();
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

/* Adds a player object: ECX the list, (connection, split-screen view or -1).
 * +3A8 and +3B0 are the bitmap of used player numbers and its bytes; the game
 * does not check that one is left. */
extern void sub_00202777_original(void);
void sub_00202777(void)
{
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
    s_standin[s_standins++] = g_eax;
    fprintf(stderr, "[MM3_PLAYERS] stand-in %d is player %u of %u\n", s_standins, MEM8(g_eax + 0x149), bytes * 8);
    fflush(stderr);
}

/* A stand-in's car: +24 the vehicle, whose +74 is the updated player object;
 * then as teleport.c finds a body. Body +20 is its speed, +BC its heading. */
void mm3_players_move(uint32_t player)
{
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

/* Around lua_dobuffer (gameplay_fixes.c): ECX state, EDX text, [ESP+4] length. */
void mm3_players_script(void (*run)(void))
{
    char k_general[sizeof k_places + 160];
    uint32_t length = MEM32(g_esp + 4), extra, bigger;
    char *text;
    if (!mm3_live_linked() || !length || length > 1024 * 1024 || !xbox_GuestMapped(g_edx, length)) {
        run();
        return;
    }
    text = (char *)XBOX_PTR(g_edx);
    if (contains(text, length, "player_is_active[") || contains(text, length, "player_in_race[")) {
        swap_same_length(text, length, "1, 8, 1 do", "1," STR(LIVE_ROOM) ", 1 do");
        swap_same_length(text, length, "rand(8) + 1", "rand(" STR(LIVE_ROOM) ") +1");
    }
    if (!contains(text, length, "function generalOnPlayerConnected(")) {
        run();
        return;
    }
    extra = (uint32_t)snprintf(k_general, sizeof k_general, "%s", k_places);
    if (standins_wanted()) {                /* here the race's players exist, their cars not yet */
        s_standins = 0;
        extra += (uint32_t)snprintf(k_general + extra, sizeof k_general - extra,
            "for i = 1, %d, 1 do\n  lobbyPlayerAdd(\"Test \" .. i, lobbyGetModelId(1), lobbyGetPhyModelId(1), 0, 0)\nend\n",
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
