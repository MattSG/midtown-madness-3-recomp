/* Ported from lakshya16157/midtown-madness-3-PC-Native (GPL-3.0), adapted to this project's mod layer. */
#include <string.h>
#include "recomp_types.h"
#include "mods.h"

/* The last checkpoint an opponent reaches is not reported to the race script, so it drives up,
 * parks at the line and never finishes: the player can still win. */
#define MAX_POINTS_ADDRESS (0x00407D20u + 0x2DCu)

extern void sub_001F937C_original(void);
extern void sub_00214F74_original(void);

static uint32_t passed[16];
static uint32_t total_points;

static int checkpoint_race(void)
{
    /* The script-path switch at 1E2464 selects /Checkpoint/ for mode 3.
     * Scope this to single-player, whose logic_checkpoint.lua uses the
     * same total for every car. */
    return MEM32(0x00407C1Cu) == 3u && MEM32(0x00407C20u) == 0u;
}

static int guest_range(uint32_t address, uint32_t size)
{
    return address >= 0x10000u && address < 0x08000000u && size <= 0x08000000u - address;
}

static int active(void)
{
    return total_points >= 2u && checkpoint_race() && MEM32(MAX_POINTS_ADDRESS) == total_points;
}

void sub_001F937C(void)
{
    sub_001F937C_original();
    if (!mm3_mod_on(MM3_MOD_STOP_FINISH)) return;
    memset(passed, 0, sizeof passed);
    total_points = checkpoint_race() ? MEM32(MAX_POINTS_ADDRESS) : 0;
    if (total_points > 1000u) total_points = 0;
}

/* The two single-player gate reporters construct exactly checkPoint("id","player").
 * Compare within the actual std::string length and require a whole Comp-- name. */
static char *checkpoint_report(uint32_t str, unsigned *opponent)
{
    static const char prefix[] = "checkPoint(\"";
    static const char separator[] = "\",\"Comp--";
    uint32_t text, length, capacity;
    unsigned index = 0;
    const char *p, *end;
    if (!guest_range(str, 0x1Cu)) return NULL;
    length = MEM32(str + 0x14u);
    capacity = MEM32(str + 0x18u);
    if (length < sizeof prefix + sizeof separator + 2u || length > 128u || length > capacity) return NULL;
    text = capacity < 16u ? str + 4u : MEM32(str + 4u);
    if (!guest_range(text, length + 1u)) return NULL;
    char *chars = (char *)XBOX_PTR(text);
    if (chars[length] || memcmp(chars, prefix, sizeof prefix - 1u)) return NULL;
    p = chars + sizeof prefix - 1u;
    end = chars + length;
    const char *quote = memchr(p, '"', (size_t)(end - p));
    if (!quote || quote == p || end - quote < (ptrdiff_t)(sizeof separator + 2u) ||
        memcmp(quote, separator, sizeof separator - 1u)) return NULL;
    p = quote + sizeof separator - 1u;
    if (*p < '0' || *p > '9') return NULL;
    while (p < end && *p >= '0' && *p <= '9') {
        index = index * 10u + (unsigned)(*p++ - '0');
        if (index >= sizeof passed / sizeof passed[0]) return NULL;
    }
    if (end - p != 2 || p[0] != '"' || p[1] != ')') return NULL;
    *opponent = index;
    return chars;
}

void sub_00214F74(void)
{
    unsigned index;
    char *chars = NULL;
    if (mm3_mod_on(MM3_MOD_STOP_FINISH) && active()) {
        uint32_t caller = MEM32(g_esp);
        if (caller == 0x0020DB2Au || caller == 0x0020E78Fu)
            chars = checkpoint_report(g_eax, &index);
    }
    if (chars) {
        if (passed[index] >= total_points - 1u) {
            chars[0] = chars[1] = '-';
            sub_00214F74_original();
            chars[0] = 'c';
            chars[1] = 'h';
            return;
        }
        ++passed[index];
    }
    sub_00214F74_original();
}
