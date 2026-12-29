#ifndef MM3_LINK_H
#define MM3_LINK_H
#include <stddef.h>
/* A typed friend code as the helper takes it: letters and digits, upper case.
 * 0 when it is too short to be one or does not fit. */
int mm3_link_code(char *out, size_t size, const char *typed);
/* Starts the helper if MM3_LINK asks for it. NULL, or what to tell the player. */
const char *mm3_link_start(void);
#endif
