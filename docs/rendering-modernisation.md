# Rendering modernisation audit

MM3 translates guest pushbuffers, texture formats, vertex programs and register
combiners to SDL GPU. The game builds the SDL GPU host. The toolkit's separate
D3D11 renderer is outside the game's active pipeline. Vulkan uses SPIR-V and
D3D12 uses DXIL for game-specific postprocessing.

| Candidate | Visual or performance return | Complexity and regression risk |
| --- | --- | --- |
| Configure the existing W-depth fog | Greater control over distant visibility without changing geometry submission or sky composition | Low. Validate start and end together and preserve the previous fog defaults. |
| End-of-scene lighting: ambient occlusion, bounced light, contact shadows, sun shafts, bloom | More local depth, and light that reacts to the scene | Moderate. Runs once per frame between the 3D view and the HUD. Off by default because screen-space estimates only know what is on screen. |
| Reuse validated texture layouts within a pushbuffer epoch | Reduce repeated CPU work in texture setup | Low. Key the complete layout and keep full content validation on the next kick. |
| Pixel shader per combiner setup (done) | The one shader that interprets the Xbox combiners used 97 % of an RTX 5080 at 150 images a second. Compiled per setup in the background and kept on disk: 230 images a second at 41 %, with the same picture. | `RECOMP_PS_SPEC=0` uses the interpreting shader only. |
| Reuse unchanged vertex-program blocks | Avoid repetitive byte comparisons on the draw path | Low. Check interpreter revisions and command-buffer identity before skipping the comparison. |
| Raise the city far plane again | Potentially more distant scenery in unobstructed views | Higher streaming risk. The preceding pass found multi-second stalls at 3× around Montmartre, so the default remains 2×. At 2× the city's 400 m blocks are loaded and drawn 5×5 around the camera instead of 3×3 (`scripts/mm3_city_blocks_seam.cmake`), so none appear in view; above 2× the blocks past 800 m are missing. Existing distance controls remain available. |
| New shadow maps, scene-wide lighting and reflection changes | Potentially large visual benefit | High. They need separation of casters, materials and render targets in guest command streams. Reflection, water, and lighting passes can have different blend and depth semantics. |
| Frustum culling, draw merging and instancing | Potentially more headroom in dense scenes | High for arbitrary guest commands. Reordering can alter blending, visibility queries, RTT feedback and callbacks. A title-side object or scene boundary is the safer place to investigate. |
| Temporal AA and expanded intermediate targets | Better edge stability or sharper effects | Moderate to high. Guest alpha-tested draws, W depth, reflections and HUD composition constrain sample and history changes. Larger targets also increase sampling and copy costs. |

## What the profiler found

The title runs its simulation and picture at 30 Hz, so a title frame has 33.3 ms.
At Montmartre it submits about 2,300 draws in roughly 50 pushbuffer kicks per
frame, and the renderer thread needed about 21 ms of those 33.3 ms. No single
stage dominated, but most of the avoidable time had one cause: work whose
result could only change once per frame was repeated on every kick or draw.

| Cause | Change |
| --- | --- |
| Every bound texture was hashed in full again on each kick | A texture unchanged for 8 frames is hashed in full once per frame and sampled (8 bytes in every 256) at later kicks |
| The vertex program was compared byte by byte for each draw | Revision stamps, bumped only when a word changes |
| Every render target was compared with guest memory on each kick | A target unchanged for 60 frames is compared in full once per frame and sampled at later kicks |
| Method runs were decoded one word at a time | Bulk segment walk in the toolkit |
| Anti-aliased targets were multiplied by the sample count twice (640x480 became 1280x960) | The clip is already in samples, so it is used as is |
| Frame interpolation searched for the kept texture for every sampler | A 4,096-entry lookup |

Sampling has a known limit: a partial CPU write that misses every sampled byte
of a steady texture or target is picked up on the next frame's full check, not
the next kick. `RECOMP_TEXTURE_CACHE_REFERENCE=1` and
`RECOMP_VSH_CACHE_REFERENCE=1` restore the full checks for comparison.

## End-of-scene pass

`src/mods/scene_post.c` works on the finished 3D view. The title's draw routine
puts the camera and the sun in the pushbuffer; the pass runs ahead of the first
draw without a depth test that blends over that target, which is the first name
tag or HUD piece. The HUD is never filtered.

- Ambient occlusion marks 32 directions around each pixel as open or blocked,
  in the manner of GTAO with a visibility bitmask, so thin objects do not
  shade like walls. The same samples collect the bounced light, and a short
  march towards the sun gives the contact shadows.
- Anti-aliasing is a post-process edge filter. `RECOMP_MSAA` selects it: the SDL
  GPU renderer never had multisampling, and the setting did nothing before.
- Sun shafts aim at the painted sun disc, which stands lower than the light
  that shades the world.
- The cars' stencil shadows were missing in widescreen, because their 320x240
  pass of 2x2 samples got a separate, narrower depth buffer. They are back.

GPU time of all effects together on an RTX 5080, single runs: 0.25 to 0.5 ms
per frame at 2x render scale on Vulkan, up to 0.37 ms on Direct3D 12, and
about 1.0 ms at 4x on Vulkan. Renderer CPU time rises by about 0.1 ms.

Split screen was checked on Vulkan only. Not checked: rain, Washington, native
Linux and GPUs of other vendors. Full-detail cars were raced against four opponents;
careers and larger fields were not tried.

## Measurements

Ryzen 7 9800X3D, RTX 5080, Quality profile, 2x render scale, hidden window.
Renderer-thread time per title frame, before and after the changes above:

| Scene | Draws | Direct3D 12 | Vulkan |
| --- | --- | --- | --- |
| Montmartre, day | 2,320 | 21.0 to 10.5 ms | 21.2 to 10.9 ms |
| Montmartre, night | 2,200 | 18.9 to 10.4 ms | 17.7 to 10.8 ms (mean of two runs) |
| Menus | 111 | 1.84 to 1.33 ms | 1.64 to 1.31 ms (mean of two runs) |
| Montmartre, day, frame interpolation on | 2,320 | 25.2 to 13.4 ms | not measured |

Values without a note are single runs. Vulkan GPU time was 10.15 before and
9.01 ms after by day, and 6.30 before and 6.53 ms after at night, one run each:
no GPU gain should be read into that. With interpolation on, the in-between
images shown at Montmartre rose from none to 17-31 per second. The worst single
frame, about 3 s, is the city load and did not change.

The title frame rate is 30 before and after: these scenes already met it on the
test machine. The saving is headroom, for slower CPUs and for frame
interpolation, which uses the time left over.

The benchmark driver records the actual executable, save and render settings,
and takes separate menu, moving, dense-view and night samples. PresentMon
intervals are useful for pacing, but its GPU fields can be empty for the
hidden swapchain. The optional bundled Vulkan query path measures GPU command
duration using the existing fence completion path. Those timings describe
commands attributed to an internal flip and exclude scanout.
