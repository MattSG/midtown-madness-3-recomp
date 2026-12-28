#ifndef MM3_RENDER_COMMANDS_H
#define MM3_RENDER_COMMANDS_H
#include "render_fog.h"
#include "scene_post.h"
/* MM3 extended-distance fog, ordered in its native NO_OPERATION stream. */
#define MM3_FOG_HEADER 0x402C0100u
#define MM3_FOG_TAG 0x58424647u
#define MM3_FOG_WORDS 12u
/* The frame's camera and sun, for the end-of-scene pass: Mm3SceneCamera. */
#define MM3_SCENE_HEADER 0x40340100u
#define MM3_SCENE_TAG 0x454E4353u
#define MM3_SCENE_WORDS 14u
void mm3_render_commands_init(void);
#endif
