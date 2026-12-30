/* Leaves out menu entries that have nothing behind them here: Microsoft's
 * downloads and player feedback, voice chat (there is no headset), Recent
 * Players, whose only use was those two, and the demos of other games, which
 * are another Xbox program. The game's menu files are not changed.
 *
 * Every object in a menu file is read by sub_001C38DA (EAX: where the pointer
 * goes, ESI: the stream), parts before wholes. So once a text on the list has
 * been read, the next button to finish is its own, and is thrown away; null is
 * what the files themselves use for an empty place. */
#include <string.h>

#include "recomp_types.h"
#include "guest_strings.h"

extern void sub_001C37E4_original(void);
extern void sub_001C38DA_original(void);
extern void sub_0023DEB7_original(void);
extern void sub_001C4017(void);

static int is(uint32_t va, const char *s) { return va && xbox_guest_cstring_equals(va, s); }

/* Drops the reference at `slot` and clears it (ESI). */
static void release(uint32_t slot)
{
    uint32_t esi = g_esi, esp = g_esp;
    g_esi = slot;
    PUSH32(g_esp, 0x001C40D8u);
    sub_001C4017();
    g_esi = esi;
    g_esp = esp;
}

/* Reads the menu file named in EAX. */
static int s_pause_players, s_cut, s_gap;
void sub_001C37E4(void)
{
    /* A button's action can name another file, which is then read in the middle of it. */
    int outer = s_pause_players, cut = s_cut, gap = s_gap;
    s_cut = s_gap = 0;
    s_pause_players = is(g_eax, "multiplayer/online/menuLivePlayers");
    sub_001C37E4_original();
    s_pause_players = outer;
    s_cut = cut;
    s_gap = gap;
}

void sub_001C38DA(void)
{
    static const char *const gone[] = { "SID_OL_DOWNLOAD", "SID_OL_RECENT_PLAYERS", "SID_FR_FEEDBACK",
                                        "SID_FR_VOICE", "SID_OPTION_VOICE_MASK", "SID_DEMOS" };
    uint32_t esp = g_esp, io = MEM32(esp + 4), slot = g_eax, object;
    uint32_t type = esp - 0x4C;                 /* the class name is still in the reader's frame */

    sub_001C38DA_original();
    if (!(object = MEM32(slot))) return;
    if (is(type, "dice::meme::WSidData")) {
        for (size_t i = 0; i < sizeof gone / sizeof *gone; i++) s_cut |= is(MEM32(object + 0xC), gone[i]);
        if (is(MEM32(object + 0xC), "SID_OFT_RECENT_PLAYERS")) {
            /* The help texts are found by the button's place: the next one takes its. */
            uint32_t end = g_esp;
            release(slot);
            g_eax = slot;
            g_esp = esp;
            MEM32(esp + 4) = io;
            sub_001C38DA_original();
            g_esp = end;
        }
    } else if (is(type, "dice::meme::TabstopNode") && s_cut) {
        uint32_t eax = g_eax;
        s_cut = 0;
        s_gap = 1;
        release(slot);
        g_eax = eax;
    } else if (is(type, "dice::meme::TransformNode") && s_gap) {
        /* The place the button was in (+4 the ones below, +8 what is in it, +C x, y,
         * width, height): those below move up. */
        s_gap = 0;
        if (!MEM32(object + 8))
            for (uint32_t below = MEM32(object + 4), kind = MEM32(object); below; below = MEM32(below + 4))
                if (MEM32(below) == kind) MEMF(below + 0x10) -= MEMF(object + 0x18);
                else if (MEM32(below) != 0x0036E710u) break;    /* TranslateNode: +4 too */
    } else if (s_pause_players && is(type, "dice::meme::MmxLivePlayersListBoxData") && MEM32(object + 0xAC)) {
        uint32_t eax = g_eax;
        release(object + 0xAC);                 /* A on yourself: nothing is left there */
        g_eax = eax;
    }
}

/* A on a player: +B0 is what a friend's row does, which was voice and feedback and,
 * for the host (407C20 is 3; 1 in System Link), Kick. */
void sub_0023DEB7(void)
{
    uint32_t list = g_ecx, friend_row = MEM32(list + 0xB0);
    if (MEM32(0x407C20u) != 3 && MEM32(0x407C20u) != 1) MEM32(list + 0xB0) = 0;
    sub_0023DEB7_original();
    MEM32(list + 0xB0) = friend_row;
}
