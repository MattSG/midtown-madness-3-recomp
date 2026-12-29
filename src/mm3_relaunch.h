#ifndef MM3_RELAUNCH_H
#define MM3_RELAUNCH_H

void mm3_relaunch_remember(int scripted);   /* first thing in main, before any setting is applied */
int mm3_relaunch(void);                     /* open the launcher's Network page; nonzero: now end the game */

#endif
