/* SDL3 GPU compile unit (see ../nv2a_bindings.hlsli and src/video/CMakeLists.txt). */
/* Props past the far plane (the longer draw distances) stay just below the depth distance_fog.hlsl takes for sky
 * (0.99999); at the full value far trees got only the sky's light haze and floated over fogged ground.
 * nv2a_sdlgpu.c sets the same for the shaders it compiles at run time. */
#define NV2A_PAST_FAR 0.99998
#include "../nv2a_bindings.hlsli"
#include "../nv2a_varyings.hlsli"
#include "../nv2a_combiner.hlsl"
