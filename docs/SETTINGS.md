# Settings and mods

The launcher opens before the game and covers display, graphics, audio, network,
controls and mods. F11 or Alt+Enter toggles fullscreen, there and in the game.

## Controls and split screen

- **Use keyboard and mouse** drives without a controller: arrows to drive and steer,
  R/F to change gear, Space for the handbrake, C for the camera.
- **Menu keys and mouse** lets you click through the game's menus.
- **Split screen players** selects 2, 3 or 4 players for Cruise and Checkpoint races.
  Up to four controllers join as you connect them, and each keeps its player if
  another is unplugged. **Controllers in use** fixes the number.
- With 3 or 4 players the game always updates 30 times a second, as on Xbox.

## Graphics

The frame limit follows your monitor's refresh rate unless you set it.
**View distance** defaults to 2x; higher values can stall in dense scenes.
**Fog start**, **Fog end** and **Fog density** adjust the distant haze and need the
Extended draw distance mod.

These effects apply to the 3D view, not the HUD or menus:

| Setting | What it does | Default |
|---|---|---|
| Anti-aliasing | Smooths edges, railings and leaves | On |
| Smooth gradients | Removes the steps from skies, haze and paint | On |
| Reflection detail | Resolution of the cars' reflections | 2x |
| Ambient occlusion | Shades corners, recesses and the ground under cars | Off |
| Bounced light | Lit surfaces colour what stands next to them | Off |
| Contact shadows | Small sun shadows at kerbs, posts and car parts | Off |
| Sun shafts | Light streaming past trees and roofs towards the sun | Off |
| Bloom | Bright light glows; highlights roll off instead of clipping | Off |

Split screen gets anti-aliasing, smooth gradients and bloom, but not the other
lighting effects.

## Mods

Fixes and visual improvements are on by default unless marked off. Cheats and
developer features are off.

| Mod | What it does |
|---|---|
| Widescreen | Wider view, HUD at the window edges |
| Extended draw distance | Draws further, with depth fog |
| Smooth skyline | Filters the distant skyline |
| Full-detail cars | Opponents and police use the player's car models (off) |
| Field of view | Adjusts the race camera |
| Console-rate simulation | Keeps the game's 30 Hz simulation at any frame rate |
| Frame interpolation | Smooth motion above 30 fps, with about 50 ms of latency (off) |
| 60 updates a second | Less input delay, but physics can differ from the Xbox (off, experimental) |
| Keyboard driving, Menu mouse | Keyboard and mouse controls |
| Lamp flare depth | Hides lamp flares behind geometry |
| Skip intro movies | Skips the startup logos and movies |
| Collision cell guard | Fixes a broken Paris collision cell (required) |
| Rental mission fix, Old-film Easter egg fix | Fix bugs in the original game |
| Unlock cars, paints, races | Cheats, separately or together (off) |
| Time limits, Opponents' difficulty, Opponents never finish, Car damage | Tune the difficulty (off) |
| Auto-activate Easter egg | Keeps the old-film, cartoon or sketch effect on in Cruise (off) |
| Hold the race | F2 freezes the race (off; not in System Link) |

[src/mods/mods.c](../src/mods/mods.c) lists every switch and its environment variable.

## From a source build

`python scripts/play.py --profile Quality` starts with 3x rendering scale, 8x
anti-aliasing, 4x detail distance and three modelled floors on nearby buildings.
Launcher settings and environment variables take precedence over the profile.

Set `RECOMP_WORLD_TRILINEAR=0` to use the original mipmap transitions instead of the
blended ones, which shimmer less.

To compare against the original distances and picture, set `MM3_MOD_DRAW_DISTANCE=0`,
`RECOMP_WORLD_TRILINEAR=0`, `MM3_FACADE_FLOORS=2`, `RECOMP_ANISO=1`, `RECOMP_MSAA=1`,
`RECOMP_EFFECT_SCALE=1`, `MM3_DEBAND=0` and `RECOMP_RENDER_SCALE=1`. Keep every other
setting the same between benchmark runs.
