#ifndef MM3_PLAYERS_H
#define MM3_PLAYERS_H

const char *mm3_live_name(void);                /* the launcher's "Your name" while linked, else NULL */
int mm3_live_linked(void);                      /* players are linked (mm3_live.c) */
void mm3_players_script(void (*run)(void));     /* run a script, changed for more players if need be */
void mm3_players_move(uint32_t player);         /* each car update: drives a test's stand-ins */
uint32_t mm3_players_number(uint32_t player);   /* the session's number for an updated car's player, or 0 */

#endif
