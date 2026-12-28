/* Split screen for three and four players: what scripts/mm3_split_screen_seam.cmake calls. */
#ifndef MM3_SPLIT_SCREEN_H
#define MM3_SPLIT_SCREEN_H
#include <stdint.h>

extern uint32_t mm3_split_count;   /* cameras of a split-screen race, 2 to 4 */
extern uint32_t mm3_split_view;    /* the one being drawn, 0 when the screen is whole */
extern uint32_t mm3_split_player;  /* the one being made */

uint32_t mm3_split_cameras(void);                       /* in the race now: 0 when the screen is whole */
uint32_t mm3_split_begin(uint32_t caller);              /* a race makes its players: how many */
uint32_t mm3_split_choice(uint32_t player);              /* puts player three's or four's car in the place this
                                                          * returns, and back when called again */
uint32_t mm3_split_pause_pad(uint32_t pad);             /* pad if player three's or four's, else player two's */
void mm3_split_rect(uint32_t out, uint32_t screen);     /* D3DVIEWPORT8 of mm3_split_view */
float mm3_split_aspect(void);
float mm3_split_fov(void);

/* Offset of a camera's slot (0x58 bytes) in the table of hiding buildings, past the fields at 0xD4..0xE4. */
#define MM3_SPLIT_SLOT(i) ((uint32_t)(i) * 0x58u + ((uint32_t)(i) & 2u) * 8u)
#define MM3_SPLIT_TWO(n) ((n) < 2u ? (n) : 2u)
#endif
