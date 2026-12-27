# Rendering modernisation audit

MM3 translates guest pushbuffers, texture formats, vertex programs and register
combiners to SDL GPU. The game builds the SDL GPU host. The toolkit's separate
D3D11 renderer is outside the game's active pipeline. Vulkan uses SPIR-V and
D3D12 uses DXIL for game-specific postprocessing.

| Candidate | Visual or performance return | Complexity and regression risk |
| --- | --- | --- |
| Configure the existing W-depth fog | Greater control over distant visibility without changing geometry submission or sky composition | Low. Validate start and end together and preserve the previous fog defaults. |
| Screen-space contact occlusion | More local depth under cars and near intersections between surfaces | Low to moderate. Fold eight depth taps into the fog pass, fade on distance and reject large depth steps. Leave it optional because screen-space estimates can create halos. |
| Reuse validated texture layouts within a pushbuffer epoch | Reduce repeated CPU work in texture setup | Low. Key the complete layout and keep full content validation on the next kick. |
| Reuse unchanged vertex-program blocks | Avoid repetitive byte comparisons on the draw path | Low. Check interpreter revisions and command-buffer identity before skipping the comparison. |
| Raise the city far plane again | Potentially more distant scenery in unobstructed views | Higher streaming risk. The preceding pass found multi-second stalls at 3× around Montmartre, so the default remains 2×. Existing distance controls remain available. |
| New shadow maps, scene-wide lighting and reflection changes | Potentially large visual benefit | High. They need separation of casters, materials and render targets in guest command streams. Reflection, water, and lighting passes can have different blend and depth semantics. |
| Frustum culling, draw merging and instancing | Potentially more headroom in dense scenes | High for arbitrary guest commands. Reordering can alter blending, visibility queries, RTT feedback and callbacks. A title-side object or scene boundary is the safer place to investigate. |
| Temporal AA and expanded intermediate targets | Better edge stability or sharper effects | Moderate to high. Guest alpha-tested draws, W depth, reflections and HUD composition constrain sample and history changes. Larger targets also increase sampling and copy costs. |

The initial Montmartre profile measured roughly 13 ms in the inclusive draw
stage, about 4 ms in texture setup and about 21–22 ms in the inclusive executor
per guest flip. These timers overlap. The scene submitted roughly 2,300 draws
per flip. The texture work includes validation and uploads, so a layout shortcut
can improve only a portion of that stage. The renderer already batches recorded
commands, skips equal uniform blocks, persists pipeline recipes and keeps native
BC textures where supported.

The benchmark driver records the actual executable, save and render settings,
and takes separate menu, moving, dense-view and night samples. PresentMon
intervals are useful for pacing, but its GPU fields can be empty for the
hidden swapchain. The optional bundled Vulkan query path measures GPU command
duration using the existing fence completion path. Those timings describe
commands attributed to an internal flip and exclude scanout.
