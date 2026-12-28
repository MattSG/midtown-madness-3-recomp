/* Full-detail cars. The car loader (sub_00220761) loads "Cars/<name>_lod1" instead of "Cars/<name>" for the
 * race opponents and the other cars the player does not drive; it writes the suffix into the name with this
 * string insert. The mod inserts nothing at that one call, so every car loads the player's model. */
#include "platform/xbox_winnt.h"
#include "recomp_types.h"
#include "mods.h"

#define LOD_SUFFIX_RETURN 0x00220885u
#define EMPTY_STRING      0x003B59B5u   /* the end of the loader's own "_lod1" */

extern void sub_00019ED1_original(void);

void sub_00019ED1(void)   /* insert(string, position, text), callee pops */
{
    if (MEM32(g_esp) == LOD_SUFFIX_RETURN && mm3_mod_on(MM3_MOD_FULL_DETAIL_CARS))
        MEM32(g_esp + 12) = EMPTY_STRING;
    sub_00019ED1_original();
}
