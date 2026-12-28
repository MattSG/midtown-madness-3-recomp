#include <string.h>
#include "render_commands.h"

/* The mods' records in the title's own pushbuffer: a tag, then plain words, all NV097_NO_OPERATION parameters. */
static int render_nop(const NvD3DState *state, uint32_t subchannel, uint32_t value)
{
    static uint32_t words[MM3_SCENE_WORDS - 2]   /* the longer record */;
    static unsigned next, count;
    static uint32_t tag;
    if (!state || subchannel != 0) { next = 0; return 0; }
    if (!next) {
        if (value != MM3_FOG_TAG && value != MM3_SCENE_TAG) return 0;
        tag = value; next = 1;
        count = (tag == MM3_FOG_TAG ? MM3_FOG_WORDS : MM3_SCENE_WORDS) - 1;
        return 1;
    }
    words[next++ - 1] = value;
    if (next == count) {
        if (tag == MM3_FOG_TAG) {
            float values[8];
            memcpy(values, words, 4 * sizeof(float));
            memcpy(values + 4, words + 6, 4 * sizeof(float));
            mm3_render_fog(state, values[0], values[1], values[2], values[3],
                                 words[4], words[5], values + 4);
        } else {
            Mm3SceneCamera camera;
            memcpy(&camera, words, sizeof camera);
            mm3_scene_post_arm(state, &camera);
        }
        next = 0;
    }
    return 1;
}

void mm3_render_commands_init(void)
{
    nv2a_pb_set_nop_hook(render_nop);
}
