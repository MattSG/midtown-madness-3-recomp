/* Ported from lakshya16157/midtown-madness-3-PC-Native (GPL-3.0). */
/* The game's list of playing sounds never keeps a sound that is gone.
 *
 * Playing a sound (0x000CB9CC) puts it on a list (0x003C6074: +4 the head node, +8 the count; a node is next, previous,
 * sound) and keeps a handle to its node at +0x80. Once a frame 0x000CE60F walks the list and updates every sound; one
 * that has ended hands its handle to a second list (0x003C6080), which is emptied after the walk. The destructor
 * (0x000CC242) takes the sound off through the handle.
 *
 * Nothing checked that. A crash report (issue 66, 2.8.11, a race) shows the walk on a sound whose memory already held a
 * file name. Two holes close here:
 *  - A sound destroyed during the walk took its node with it: the walk went on through freed memory. Such nodes now
 *    leave the list at once, are skipped, and are freed after the walk.
 *  - A sound that is still listed after its destructor, or whose memory is freed without it, is taken off. This should
 *    never happen, so the log names the game code that did it ([MM3_SOUND_LIST]). */
#include <stdio.h>
#include "recomp_types.h"
#include "mm3_sound_list.h"

#define SOUND_VTABLE 0x003727C8u
#define SOUND_HANDLE 0x80u
#define LIST 0x003C6074u
#define ENDED 0x003C6080u               /* +4 first handle, +8 end */

void sub_000CC242_original(void);
void sub_000CE547_original(void);
void sub_000CC34E(void);
void sub_00170ED1(void);

static unsigned s_walking;
static uint32_t s_later;               /* retired nodes linked through their previous field */

static int guest(uint32_t at, uint32_t bytes)
{
    return at >= 0x00010000u && at < 0x08000000u - bytes && !(at & 3u);
}

static void game_delete(uint32_t block)
{
    uint32_t kept_eax = g_eax, kept_ecx = g_ecx, kept_edx = g_edx;
    PUSH32(g_esp, block);
    PUSH32(g_esp, 0x000CE564u);
    sub_00170ED1();
    g_esp += 4u;
    g_eax = kept_eax; g_ecx = kept_ecx; g_edx = kept_edx;
}

static void unlink_node(uint32_t node)
{
    uint32_t next = MEM32(node), previous = MEM32(node + 4u);
    MEM32(previous) = next;
    MEM32(next + 4u) = previous;
    MEM32(LIST + 8u) -= 1u;
    /* A walker may still need this node's next link. Its previous link is
     * free once the node is unlinked. */
    MEM32(node + 8u) = 0;
    if (!s_walking) game_delete(node);
    else {
        MEM32(node + 4u) = s_later;
        s_later = node;
    }
}

/* The node of `sound`, 0 when it is not listed. */
static uint32_t node_of(uint32_t sound)
{
    uint32_t head = MEM32(LIST + 4u), node, left = 4096u;
    if (!guest(head, 12u)) return 0;
    for (node = MEM32(head); node != head && guest(node, 12u) && left--; node = MEM32(node))
        if (MEM32(node + 8u) == sound) return node;
    return 0;
}

/* It ended in this very walk: the game takes the node off right after it. */
static int ended(uint32_t node)
{
    uint32_t at = MEM32(ENDED + 4u), end = MEM32(ENDED + 8u);
    if (!guest(at, 4u) || end < at || !guest(end, 4u)) return 0;
    for (; at < end; at += 4u)
        if (guest(MEM32(at), 4u) && MEM32(MEM32(at)) == node) return 1;
    return 0;
}

static void drop(uint32_t sound, const char *what)
{
    static unsigned reports;
    uint32_t node = node_of(sound);
    if (!node) return;
    if (ended(node)) { MEM32(node + 8u) = 0; return; }
    if (reports < 16u) {
        char text[256];
        unsigned i, found = 0;
        int at = snprintf(text, sizeof text, "[MM3_SOUND_LIST] sound %08X %s while listed as playing; taken off. "
                          "Game code on the stack:", sound, what);
        for (i = 0; i < 64u && found < 8u && at < (int)sizeof text - 12; ++i) {
            uint32_t word = MEM32(g_esp + 4u * i);
            if (word < 0x00012000u || word >= 0x00259180u) continue;
            at += snprintf(text + at, sizeof text - (size_t)at, " %08X", word);
            ++found;
        }
        ++reports;
        fprintf(stderr, "%s\n", text);
    }
    unlink_node(node);
}

/* From the game's free (recomp_manual.c). A destroyed sound has its base class's vtable by then. */
void mm3_sound_list_freed(uint32_t block)
{
    if (guest(block, 0xA8u) && MEM32(block) == SOUND_VTABLE) drop(block, "freed without its destructor");
}

void sub_000CC242(void)
{
    uint32_t sound = g_ecx;
    sub_000CC242_original();
    drop(sound, "destroyed");
}

/* Takes the node behind handle EDI off the list and frees both; the destructor's only. */
void sub_000CE547(void)
{
    uint32_t handle = g_edi, node;
    if (!s_walking || !handle) { sub_000CE547_original(); return; }
    node = MEM32(handle);
    if (node != MEM32(LIST + 4u)) unlink_node(node);
    game_delete(handle);
    g_esp += 4u;                        /* ret */
}

/* The walk: stdcall (seconds). */
void sub_000CE60F(void)
{
    uint32_t seconds = MEM32(g_esp + 4u), head = MEM32(LIST + 4u), node;
    uint32_t kept_ebx = g_ebx, kept_esi = g_esi, kept_edi = g_edi;

    g_eax = head;
    if (head) {
        ++s_walking;
        for (node = MEM32(head); node != head; node = MEM32(node)) {
            uint32_t sound = MEM32(node + 8u);
            if (!sound) continue;
            g_ebx = head; g_edi = node; g_esi = sound;
            PUSH32(g_esp, seconds);
            PUSH32(g_esp, 0x000CE637u);
            sub_000CC34E();
        }
        --s_walking;
        while (!s_walking && s_later) {
            uint32_t retired = s_later;
            s_later = MEM32(retired + 4u);
            game_delete(retired);
        }
    }
    g_ebx = kept_ebx; g_esi = kept_esi; g_edi = kept_edi;
    g_esp += 8u;                        /* ret 4 */
}

/* The last of a list, ECX, +10 its count. The game has 64 buffers to place sounds in the world with (0x00407628, +C the
 * list of free ones) and takes the last of them without looking at the count: with none left it used whatever lies
 * before the list as a buffer and ruined its heap. The start of a race with 60 cars gets there. Its callers know what to do
 * with a buffer of 0, so an empty list gives one: the count itself. */
void sub_00079626_original(void);
void sub_00079626(void)
{
    static int said;
    if (g_ecx != MEM32(0x00407628u) + 0xCu || MEM32(g_ecx + 0x10u)) { sub_00079626_original(); return; }
    if (!said) {
        said = 1;
        fprintf(stderr, "[MM3_SOUNDS] all 64 buffers for sounds in the world are in use\n");
    }
    g_eax = g_ecx + 0x10u;
    g_esp += 4u;                        /* ret */
}
