/* The opponents' last checkpoint report must not reach the race script; everything else must. */
#include <assert.h>
#include <stdio.h>
#include "../src/mods/stop_finish.c"

ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint32_t g_eax, g_esp;

enum { STRING = 0x17000, TEXT = 0x18000, STACK = 0x19000 };
static unsigned char memory[0x410000];
static int enabled;
static unsigned delivered, suppressed;

int mm3_mod_on(int mod) { return mod == MM3_MOD_STOP_FINISH && enabled; }
void sub_001F937C_original(void) {}
void sub_00214F74_original(void)
{
    if (MEM8(TEXT) == '-') ++suppressed;
    else ++delivered;
}

static void script(const char *command, uint32_t caller)
{
    strcpy((char *)XBOX_PTR(TEXT), command);
    MEM32(STRING + 4) = TEXT;
    MEM32(STRING + 0x14) = (uint32_t)strlen(command);
    MEM32(STRING + 0x18) = 63;
    MEM32(STACK) = caller;
    g_eax = STRING;
    g_esp = STACK;
    sub_00214F74();
    assert(!strcmp((const char *)XBOX_PTR(TEXT), command));   /* the caller's string is put back */
}

/* A race of three checkpoints, four reports: how many the script never saw. */
static unsigned race(int on, uint32_t mode, uint32_t players, const char *command)
{
    enabled = on;
    MEM32(0x00407C1C) = mode;
    MEM32(0x00407C20) = players;
    MEM32(MAX_POINTS_ADDRESS) = 3;
    suppressed = delivered = 0;
    sub_001F937C();
    for (int i = 0; i < 4; ++i) script(command, i & 1 ? 0x0020DB2Au : 0x0020E78Fu);
    assert(suppressed + delivered == 4);
    return suppressed;
}

int main(void)
{
    const char *gate = "checkPoint(\"CP-2\",\"Comp--0\")";
    g_xbox_mem_offset = (ptrdiff_t)memory;
    assert(race(0, 3, 0, gate) == 0);                                  /* mod off */
    assert(race(1, 0, 0, gate) == 0);                                  /* another mode */
    assert(race(1, 3, 1, gate) == 0);                                  /* multiplayer */
    assert(race(1, 3, 0, "checkPoint(\"CP-2\",\"Human-0\")") == 0);    /* the player */
    assert(race(1, 3, 0, "checkPoint(\"CP-2\",\"Comp--0junk\")") == 0);
    assert(race(1, 3, 0, gate) == 2);                                  /* the first two count */
    assert(race(1, 3, 0, gate) == 2);                                  /* and again next race */
    script(gate, 0);                                                   /* not a checkpoint reporter */
    assert(suppressed == 2);
    puts("PASS: opponents never report their last checkpoint");
    return 0;
}
