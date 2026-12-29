# Troubleshooting

## Known issues

- [Online play](ONLINE.md) and System Link are highly experimental. Signing in to
  Insignia is untested.
- Linux has only been checked on WSL. Missions and native GPUs need testers.
- Without the Frame interpolation mod, frame rates above 30 repeat frames.

## Audio stutters

Set **Audio > Sound processor > Off** in the launcher.

## An Xbox save shows as damaged

Import it with the builder's **Import save** button, or from a clone:

```sh
python tools/saves/resign_save.py --import <folder>
```

## The build stops

Press **Build** again; it continues where it stopped. The install folder's path must
not contain spaces.

If a clone made before 2026-11-08 reports `SDL3 patch ... corrupt patch`, run this
from the clone, deleting the file between the two commands:

```sh
git rm --cached src/host_sdl3/sdl3-d3d12-descriptors.patch
# delete src/host_sdl3/sdl3-d3d12-descriptors.patch
git checkout HEAD -- src/host_sdl3/sdl3-d3d12-descriptors.patch
```

## Fullscreen freezes on Linux

1. From the install folder, run
   `RECOMP_STALL_LOG="$HOME/mm3-stalls.txt" ./mm3_recomp`.
2. Reproduce the freeze, wait for the picture to resume, then quit.
3. Attach the log to a
   [bug report](https://github.com/MattSG/midtown-madness-3-recomp/issues).

The log records the SDL backends and every frame that took at least 250 ms. Loading
screens and pauses can appear in it too. Each run replaces it.
