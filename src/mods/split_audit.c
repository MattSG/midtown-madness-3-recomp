/* Split screen draws the city once for each player, but what moves while it is drawn must move once an update:
 * the title steps a siren's lamp as it draws it, so four players saw it flash four times too fast.
 *
 * MM3_SPLIT_AUDIT=1 looks for all of that kind. Every eighth update it copies the guest's memory at the start of
 * each view and of the next two updates, and after every 24 such looks logs
 *   view: what moved by the same amount in two or more views;
 *   rate: what each update moves by its step (or that part of a turn) times the number of views.
 * tools/game_test/split_clocks.py runs it. It changes nothing in the game, but each look takes a while. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "kernel/xbox_memory_layout.h"
#include "split_screen.h"

enum { LOOKS = 24, EVERY = 8, FIRST = 0x10000 };
/* What the title can reach: its objects also live above the console's 64 MB. */
#define SIZE (g_xbox_map_size - FIRST)
static uint32_t *s_copy[6];     /* the views' starts, then the next two updates' */
static uint8_t *s_view, *s_rate;        /* in how many looks each word did it */
static unsigned s_looks, s_update, s_after;

static float as_float(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

/* The step from a to b if it is also that from c to d: 1 a whole number, 2 a float, else 0. */
int mm3_split_same_step(uint32_t a, uint32_t b, uint32_t c, uint32_t d, float *step)
{
    float x = as_float(a), y = as_float(b), z = as_float(c), w = as_float(d);
    if (a == b || c == d) return 0;
    if (b - a == d - c && (b - a < 0x10000u || a - b < 0x10000u) && !(fabsf(x) > 1e-6f && fabsf(x) < 1e6f)) {
        *step = (float)(int32_t)(b - a);
        return 1;
    }
    if (!(fabsf(x) < 1e6f && fabsf(y) < 1e6f && fabsf(z) < 1e6f && fabsf(w) < 1e6f) || fabsf(y - x) < 1e-5f) return 0;
    /* As near as the numbers can say. */
    if (fabsf((y - x) - (w - z)) > fabsf(y - x) * 0.002f + (fabsf(x) + fabsf(w)) * 2.4e-7f) return 0;
    *step = y - x;
    return 2;
}

/* The step a word takes in each view that moves it, if two or more do: not every player sees everything. */
int mm3_split_view_step(const uint32_t *at, uint32_t views, float *step)
{
    uint32_t k, first = views;
    int kind = 0;
    for (k = 0; k + 1 < views; ++k) {
        if (at[k] == at[k + 1]) continue;
        if (first == views) { first = k; continue; }
        if (!(kind = mm3_split_same_step(at[first], at[first + 1], at[k], at[k + 1], step))) return 0;
    }
    return kind;
}

/* Does what moves by step in an update of dt run as many times too fast as there are views? */
int mm3_split_too_fast(float step, float dt, uint32_t views)
{
    float n = fabsf(step) / (dt * (float)views);
    return fabsf(n - 1.0f) < 0.004f || fabsf(n / 6.2831853f - 1.0f) < 0.004f;
}

static void copy(unsigned to)
{
    memcpy(s_copy[to], (const void *)XBOX_PTR(FIRST), SIZE);
}

/* The object a word is in, as the class its first word names. */
static void report(const char *what, uint32_t word, unsigned hits, int kind, float step)
{
    uint32_t back, address = FIRST + word * 4u, table = 0;
    for (back = 0; back < 0x400u && back <= word; ++back) {
        uint32_t v = s_copy[0][word - back];
        if (v >= 0x00360000u && v < 0x003B0000u && !(v & 3u) && MEM32(v) >= 0x00011000u && MEM32(v) < 0x00360000u) { table = v; break; }
    }
    fprintf(stderr, "[SPLIT] %s %08X in %u of %u: class %08X +%X %s step %.5f now %08X\n", what, address, hits, s_looks,
            table, table ? back * 4u : 0, kind == 1 ? "count" : "float", step, MEM32(address));
}

static void compare(unsigned views)
{
    uint32_t i, k, words = (uint32_t)(SIZE / 4u);
    float dt = MEMF(MEM32(0x003C55A0u) + 0x1BCu), step;
    int last = ++s_looks == LOOKS;
    for (i = 0; i < words; ++i) {
        uint32_t at[4];
        int kind;
        if (!last && !(i & 1023u)) {            /* most of the memory stands still */
            for (k = 1; k < 6 && ((k == 3 && views == 3) || !memcmp(s_copy[0] + i, s_copy[k] + i, 4096)); ++k) {}
            if (k == 6) { i += 1023u; continue; }
        }
        for (k = 0; k < views; ++k) at[k] = s_copy[k][i];
        if ((kind = mm3_split_view_step(at, views, &step)) != 0) ++s_view[i];
        if (last && s_view[i] >= LOOKS / 2) report("view", i, s_view[i], kind, kind ? step : 0);
        kind = s_copy[0][i] == s_copy[4][i] ? 0 : mm3_split_same_step(s_copy[0][i], s_copy[4][i], s_copy[4][i], s_copy[5][i], &step);
        if (kind == 2 && mm3_split_too_fast(step, dt, views)) ++s_rate[i];
        if (last && s_rate[i] >= LOOKS / 2) report("rate", i, s_rate[i], kind, kind ? step : 0);
    }
    if (last) {
        fprintf(stderr, "[SPLIT] done: %u views, step %.5f\n", views, dt);
        memset(s_view, 0, words);
        memset(s_rate, 0, words);
        s_looks = 0;
    }
    fflush(stderr);
}

/* A view begins. Two cannot show that they move alike, so it takes three or four. */
void mm3_split_audit(uint32_t view, uint32_t views)
{
    static int on = -1;
    unsigned i;
    if (on < 0) on = getenv("MM3_SPLIT_AUDIT") != NULL;
    if (!on || views < 3) return;
    if (!s_view) {
        size_t size = SIZE;
        s_view = calloc(size / 4, 1);
        s_rate = calloc(size / 4, 1);
        for (i = 0; i < 6; ++i) s_copy[i] = malloc(size);
        if (!s_view || !s_rate || !s_copy[0] || !s_copy[1] || !s_copy[2] || !s_copy[3] || !s_copy[4] || !s_copy[5]) { on = 0; return; }
    }
    if (view == 0) {
        s_after = s_update++ % EVERY;
        if (s_after == 1 || s_after == 2) copy(3 + s_after);
        if (s_after == 2) compare(views);
    }
    if (s_after == 0) copy(view);
}
