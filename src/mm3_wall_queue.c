/* Measure the fixed tables used by the city wall pass. The original
 * allocators return failure without logging the geometry they skip. */
#include "platform/xbox_winnt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#include "mm3_wall_queue.h"

extern void sub_00162DE7_original(void);
extern void sub_00162E6D_original(void);
extern void sub_00162EBA_original(void);
extern void sub_00162EF3_original(void);
extern void sub_00163481_original(void);

enum { WALL_BLOCKS, WALL_LIGHTS, WALL_LIGHT_VERTICES, WALL_FAR_WALLS, WALL_OPAQUE, WALL_BLENDED, WALL_TABLES };
static RECOMP_TLS unsigned refused[WALL_TABLES];
static RECOMP_TLS unsigned peak[WALL_TABLES];
static RECOMP_TLS unsigned passes;
static RECOMP_TLS ULONGLONG last_report;
static RECOMP_TLS int trace_mode;

void mm3_wall_refused(unsigned stream)
{
    ++refused[WALL_OPAQUE + stream];
}

void sub_00162DE7(void)
{
    sub_00162DE7_original();
    if (!LO8(g_eax)) ++refused[WALL_BLOCKS];
}

void sub_00162E6D(void)
{
    sub_00162E6D_original();
    if (!g_eax) ++refused[WALL_LIGHTS];
}

void sub_00162EBA(void)
{
    sub_00162EBA_original();
    if (!g_eax) ++refused[WALL_LIGHT_VERTICES];
}

void sub_00162EF3(void)
{
    sub_00162EF3_original();
    if (!g_eax) ++refused[WALL_FAR_WALLS];
}

/* edi points to the wall queue just before it is drawn. */
void sub_00163481(void)
{
    const uint32_t q = g_edi;
    const ULONGLONG now = GetTickCount64();
    unsigned lost = 0, i;
    if (!trace_mode) {
        const char *value = getenv("MM3_WALL_TRACE");
        trace_mode = value && !strcmp(value, "1") ? 1 : -1;
    }
    if (trace_mode > 0) {
        const unsigned used[WALL_TABLES] = {
            MEM32(q + 0x1E74), MEM32(q + 0x1E4C), MEM32(q + 0x44),
            MEM32(q + 0x1F80) + MEM32(q + 0x1F84),
            MEM32(q + 0x1EC8) + MEM32(q + 0x1ECC),
            MEM32(q + 0x1F24) + MEM32(q + 0x1F28),
        };
        for (i = 0; i < WALL_TABLES; ++i)
            if (used[i] > peak[i]) peak[i] = used[i];
    }
    ++passes;
    if (now - last_report >= 1000u) {
        for (i = 0; i < WALL_TABLES; ++i) lost += refused[i];
        if (trace_mode > 0 || lost)
            fprintf(stderr, "[MM3_WALLS] city %08X %u passes:"
                            " city blocks %u/%u (%u refused) lit buildings %u/%u (%u refused)"
                            " light vertices %u/%u (%u refused) far walls %u/%u (%u refused)"
                            " opaque walls %u/%u (%u refused) blended walls %u/%u (%u refused)\n",
                    MEM32(q + 0x1F90), passes, peak[WALL_BLOCKS], MM3_WALL_BLOCKS, refused[WALL_BLOCKS],
                    peak[WALL_LIGHTS], MM3_WALL_LIGHT_BATCHES, refused[WALL_LIGHTS],
                    peak[WALL_LIGHT_VERTICES], MEM32(q + 0x48), refused[WALL_LIGHT_VERTICES],
                    peak[WALL_FAR_WALLS], MEM32(q + 0x1F88), refused[WALL_FAR_WALLS],
                    peak[WALL_OPAQUE], MEM32(q + 0x1ED0), refused[WALL_OPAQUE],
                    peak[WALL_BLENDED], MEM32(q + 0x1F2C), refused[WALL_BLENDED]);
        memset(refused, 0, sizeof refused);
        memset(peak, 0, sizeof peak);
        passes = 0;
        last_report = now;
    }
    sub_00163481_original();
}
