/* Friend codes reach a command line: only letters and digits may pass. */
#undef NDEBUG
#define _GNU_SOURCE
#include <assert.h>
#include "../src/mm3_link.c"
#if !defined(_WIN32)
int _putenv_s(const char *name, const char *value) { return setenv(name, value, 1); }
#endif
int main(void)
{
    char c[65];
    assert(mm3_link_code(c, sizeof c, " abcd-EFGH jk23 ") && !strcmp(c, "ABCDEFGHJK23"));
    assert(mm3_link_code(c, sizeof c, "abcd\" & calc ' ;efghjk") && !strcmp(c, "ABCDCALCEFGHJK"));
    assert(!mm3_link_code(c, sizeof c, "ABCD-EFGH") && !mm3_link_code(c, sizeof c, NULL));
    assert(!mm3_link_code(c, 12, "ABCDEFGHJKLM") && mm3_link_code(c, 13, "ABCDEFGHJKLM"));
    puts("PASS: friend codes");
    return 0;
}
