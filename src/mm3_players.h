#ifndef MM3_PLAYERS_H
#define MM3_PLAYERS_H

const char *mm3_live_name(void);                /* the launcher's "Your name" while linked, else NULL */
int mm3_live_linked(void);                      /* players are linked (mm3_live.c) */
void mm3_players_script(void (*run)(void));
void mm3_players_move(uint32_t player);     /* each car update: drives a test's stand-ins */     /* run a script, changed for more players if need be */

#endif
