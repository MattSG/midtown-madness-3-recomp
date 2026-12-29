# Midtown Madness 3 recompilation for PC

A native Windows and Linux port of the Xbox game Midtown Madness 3, made with
[xboxrecomp](https://github.com/MattSG/xboxrecomp). No game files are included;
you need a dump of your own disc.

**Experimental and AI-assisted.** Windows x64 is fully playable. Linux x64 builds
and runs but needs testing. macOS is not supported.

| | | |
|---|---|---|
| ![Midtown Madness 3 PC port: driving a van through Paris](docs/media/paris-day.jpg) | ![Midtown Madness 3 PC port: Paris at night](docs/media/paris-night.jpg) | ![Midtown Madness 3 PC port: Paris street, bumper camera](docs/media/paris-street.jpg) |

## Build and play

The game is compiled on your PC from your own disc, so a few build tools are needed:

- **Windows:** Python 3.12+, Git, CMake and Visual Studio 2022+ with **Desktop
  development with C++** and **C++ CMake tools for Windows**.
- **Linux** (Ubuntu/Debian; x86-64 with a Vulkan driver):

  ```sh
  sudo apt install git python3 python3-venv build-essential cmake ninja-build pkg-config \
    libssl-dev libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev \
    libxkbcommon-dev libxkbcommon-x11-0 libwayland-dev wayland-protocols libegl1-mesa-dev libdrm-dev libgbm-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libvulkan-dev
  ```

- **Linux** (Arch/CachyOS, x86-64 with a Vulkan driver). CMake uses an installed
  SDL3 or builds it automatically if missing.

  ```sh
  sudo pacman -S --needed base-devel git python cmake ninja pkgconf openssl ffmpeg \
    libx11 libxext libxrandr libxcursor libxi libxss libxtst libxkbcommon libxkbcommon-x11 wayland \
    wayland-protocols libglvnd libdrm mesa alsa-lib libpulse libpipewire systemd-libs \
    dbus vulkan-headers vulkan-icd-loader
  ```

Then download the builder from [Releases](https://github.com/MattSG/midtown-madness-3-recomp/releases/latest)
(on Linux, `chmod +x mm3-builder-linux` first) and run it:

1. Choose your disc image (**Check SHA** verifies it) and an install folder
   (its path must not contain spaces).
2. Choose the graphics API, then **Build**. The builder downloads the source into
   the install folder, builds (about 30 minutes the first time), installs the game
   and deletes the temporary files. If it stops, **Build** again continues.
3. **Launch game**, adjust settings, press **Play**. Later, run `mm3_recomp`
   from the install folder.

From a clone instead (for development):

```sh
git clone --recurse-submodules https://github.com/MattSG/midtown-madness-3-recomp.git
cd midtown-madness-3-recomp
python scripts/setup.py --iso "<disc image>"   # then python scripts/play.py
```

### Diagnosing Linux fullscreen freezes

From the install folder, run `RECOMP_STALL_LOG="$HOME/mm3-stalls.txt" ./mm3_recomp`.
Reproduce the freeze, wait for the picture to resume, then quit. Each run replaces
the log. It records the SDL backends and frames taking at least 250 ms, including
time spent acquiring the swapchain image, submitting commands, waiting for the GPU
and pacing frames. Pauses and loading screens can also appear in the log.

### Discs

Tested: the USA redump ISO and the Europe/Australia XISO. Other dumps work if their
game code matches; the builder checks before building.

## Settings

The launcher covers display, graphics, audio, network, controls and mods.
F11 or Alt+Enter toggles fullscreen.

- Up to four controllers join as you connect them, for split screen; each keeps
  its player if another is unplugged. **Controllers in use** fixes the number.
- **Split screen players** selects 2, 3 or 4 players for Cruise and Checkpoint
  races. Additional players use the next connected controllers.
  With 3 or 4 the game steps at 30 a second, as on Xbox, whatever the 60 Hz mod says.
- **Use keyboard and mouse** to drive without a controller (arrows, R/F gears,
  Space handbrake, C camera).
- **Menu keys and mouse** to click through game menus.
- If audio stutters, set **Audio > Sound processor > Off**.

World materials with authored mipmaps blend adjacent levels to reduce
shimmering during motion. Set `RECOMP_WORLD_TRILINEAR=0` to use the original
mip transitions.

The Quality profile (`python scripts/play.py --profile Quality`) uses 3×
rendering scale, 8× anti-aliasing,
4× detail distance and models the lowest three floors of nearby buildings.
The launcher settings and explicit environment overrides take precedence.
The frame limit follows the monitor's refresh rate unless set.
City view distance defaults to 2×, with the city loaded that far in
single-screen play. Higher values are available under
**View distance** and can cause frame stalls in dense scenes.

**Fog start**, **Fog end** and **Fog density** control the extended-view haze.
The start and end are fractions of the current camera's far plane, and the
defaults preserve the previous fog curve. They need the extended draw-distance
mod.

These effects run on the finished 3D view, before the HUD, on Vulkan and
Direct3D 12:

| Setting | What it does | Launcher default |
|---|---|---|
| Anti-aliasing | Smooths edges, railings and leaves | On |
| Smooth gradients | Removes the steps from skies, haze and paint | On |
| Reflection detail | Resolution of the cars' reflections | 2x |
| Ambient occlusion | Shades corners, recesses and the ground under cars | Off |
| Bounced light | Lit surfaces colour what stands next to them | Off |
| Contact shadows | Small sun shadows at kerbs, posts and car parts | Off |
| Sun shafts | Light streaming past trees and roofs towards the sun | Off |
| Bloom | Bright light glows; highlights roll off instead of clipping | Off |

Split screen gets the edge smoothing, gradients and bloom, without the
lighting effects. Menus are left alone.

For a stock-distance comparison set `MM3_MOD_DRAW_DISTANCE=0`,
`RECOMP_WORLD_TRILINEAR=0`, `MM3_FACADE_FLOORS=2`,
`RECOMP_ANISO=1`, `RECOMP_MSAA=1`, `RECOMP_EFFECT_SCALE=1`, `MM3_DEBAND=0`
and `RECOMP_RENDER_SCALE=1`. Keep the remaining settings
identical between benchmark runs.

## Xbox saves

Saves copied from an Xbox show as damaged until they are re-signed for this port.
Use the builder's **Import save** button and pick the `UDATA` folder, its `4d53002a`
folder or a single save. It re-signs a copy into your saves; a save with the same
name is moved to `save-backups` first. Terminal: `python tools/saves/resign_save.py --import <folder>`.

## Mods

Visual and gameplay fixes are on by default; cheats and developer features are off.

| Mod | What it does |
|---|---|
| Widescreen | Wider view, HUD at the window edges |
| Extended draw distance | Draw further, with depth fog |
| Smooth skyline | Filter the distant skyline |
| Full-detail cars | Opponents and police use the player's car models (off) |
| Field of view | Adjust the race camera |
| Console-rate simulation | Keep the game's 30 Hz simulation at any frame rate |
| Frame interpolation | Smooth motion above 30 fps, about 50 ms of latency (off) |
| 60 updates a second | Less input delay; physics can differ from the Xbox (off, experimental) |
| Keyboard driving / Menu mouse | Keyboard and mouse controls |
| Lamp flare depth | Hide lamp flares behind geometry |
| Skip intro movies | Skip startup logos and movies |
| Collision cell guard | Fix a broken Paris collision cell (required) |
| Rental mission / Old-film fixes | Fix original game bugs |
| Unlock cars, paints, races | Cheats, separately or together (off) |
| Time limits, Opponents' difficulty, Opponents never finish, Car damage | Tune difficulty (off) |
| Auto-activate Easter egg | Keep the old-film, cartoon or sketch effect on in Cruise (off) |
| Hold the race | F2 freezes the race (off; not in System Link) |

[src/mods/mods.c](src/mods/mods.c) lists every switch.

## Known issues

- System Link and Insignia are highly experimental.
- Linux has only been checked on WSL; missions and native GPUs need testers.
- Without Frame interpolation, frame rates above 30 repeat frames.
- "SDL3 patch ... corrupt patch" on build (clones before 2026-11-08): run
  `git rm --cached src/host_sdl3/sdl3-d3d12-descriptors.patch`, delete the file, then
  `git checkout -- src/host_sdl3/sdl3-d3d12-descriptors.patch`.

## More

- [Contributing](CONTRIBUTING.md) · [Docs](docs/) · [Test harness](tools/game_test/README.md)
- Car editor and model tools: [mm3-car-tools](https://github.com/MattSG/mm3-car-tools) (`tools/car-tools`).
- Generic runtime fixes go to the [xboxrecomp fork](https://github.com/MattSG/xboxrecomp) (`tools/xboxrecomp`).

## Uninstall

Delete the install folder. Saves are kept in `%LOCALAPPDATA%\xboxrecomp` (Linux:
`~/.local/share/xboxrecomp`); delete that too to remove them. Other xboxrecomp
games may use the same folder.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io), certificate by
[SignPath Foundation](https://signpath.org). Approval is pending, so current releases are
unsigned. See the full [code signing policy](docs/CODE_SIGNING.md) for roles and privacy.

## Legal

Unofficial and unaffiliated with Microsoft, Xbox or DICE. Don't upload game files,
disc images, generated game code, DLC, BIOS files, keys or saves. Project code is
[GPL-3.0-only](LICENSE) (earlier revisions MIT); third-party code keeps its own
licence, see [THIRD_PARTY.md](THIRD_PARTY.md), including work from
[lakshya16157's PC Native fork](https://github.com/lakshya16157/midtown-madness-3-PC-Native).
Midtown Madness 3 belongs to its rights holders.
