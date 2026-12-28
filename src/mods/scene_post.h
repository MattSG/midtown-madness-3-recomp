#ifndef MM3_SCENE_POST_H
#define MM3_SCENE_POST_H
#include "nv2a_d3d11.h"
/* The race camera of a frame, sent down the pushbuffer by its fog step (draw_distance.c). */
typedef struct {
    float depth_to_world;        /* metres per depth-buffer unit */
    float projection_x, projection_y;
    float sun[3];                /* view space: x right, y up, z forwards; the way the light travels */
    float sun_rgb[3];
    float disc[3];               /* view space, towards the disc painted on the sky */
} Mm3SceneCamera;
/* The scene now being drawn on this target ends at the first 2D draw after it: see scene_post.c. */
void mm3_scene_post_arm(const NvD3DState *state, const Mm3SceneCamera *camera);
void mm3_scene_post_init(void);
#endif
