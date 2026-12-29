# Midtown Madness 3 PC port (static recompilation)

[![Latest release](https://img.shields.io/github/v/release/MattSG/midtown-madness-3-recomp)](https://github.com/MattSG/midtown-madness-3-recomp/releases/latest)
[![Tests](https://github.com/MattSG/midtown-madness-3-recomp/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/MattSG/midtown-madness-3-recomp/actions/workflows/build.yml)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)

Play the original Xbox racing game **Midtown Madness 3** natively on Windows and
Linux, without an emulator. Your own disc is translated to native x64 code by
[xboxrecomp](https://github.com/MattSG/xboxrecomp), with widescreen, high
resolutions, smooth motion, split screen and mods.

**No game files are included: you need a dump of your own disc.** The project is
experimental and AI-assisted.

| | | |
|---|---|---|
| ![Midtown Madness 3 PC port: driving a van through Paris](docs/media/paris-day.jpg) | ![Midtown Madness 3 PC port: Paris at night](docs/media/paris-night.jpg) | ![Midtown Madness 3 PC port: Paris street, bumper camera](docs/media/paris-street.jpg) |

## Features

- **Modern display:** widescreen with the HUD at the screen edges, high
  resolutions, adjustable field of view, Vulkan and Direct3D 12.
- **High frame rates:** optional frame interpolation for smooth motion while the
  game keeps its original 30 Hz physics.
- **Better picture:** longer draw distance, anti-aliasing and sharper reflections,
  plus optional ambient occlusion, sun shafts and bloom.
- **Split screen for 2 to 4 players** in Cruise and Checkpoint races.
- **Online play with a friend code** and no port forwarding
  ([experimental, source builds only for now](docs/ONLINE.md)).
- **Controllers, keyboard and mouse**, with remappable controls.
- **Mods:** bug fixes, difficulty, car damage and unlocks, each with its own switch.
- **Xbox saves:** import your original progress.

[All settings and mods](docs/SETTINGS.md)

| Platform | Status |
|---|---|
| Windows x64 | Fully playable |
| Linux x64 | Builds and runs; only checked on WSL, testers wanted |
| macOS | Not supported |

## Quick start

You need a Midtown Madness 3 disc image and the build tools below. The USA redump
ISO and the Europe/Australia XISO are tested; other dumps work if their game code
matches, which the builder checks first.

1. Install the build tools for [Windows](#windows) or [Linux](#linux).
2. Download the builder from the
   [latest release](https://github.com/MattSG/midtown-madness-3-recomp/releases/latest)
   and run it. On Linux, first run `chmod +x mm3-builder-linux`.
3. Choose your disc image and an install folder with no spaces in its path.
4. Choose the graphics API and press **Build**. The first build takes about 30
   minutes. If it stops, press **Build** again to continue.
5. Press **Launch game**, adjust the settings and press **Play**.

After that, run `mm3_recomp` from the install folder.

### Windows

Install Python 3.12+, Git, CMake, and Visual Studio 2022+ with **Desktop
development with C++** and **C++ CMake tools for Windows**.

### Linux

You need an x86-64 PC with a Vulkan driver and these packages.

<details>
<summary>Ubuntu / Debian</summary>

```sh
sudo apt install git python3 python3-venv build-essential cmake ninja-build pkg-config \
  libssl-dev libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev \
  libxkbcommon-dev libxkbcommon-x11-0 libwayland-dev wayland-protocols libegl1-mesa-dev libdrm-dev libgbm-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libvulkan-dev
```

</details>

<details>
<summary>Arch / CachyOS</summary>

```sh
sudo pacman -S --needed base-devel git python cmake ninja pkgconf openssl ffmpeg \
  libx11 libxext libxrandr libxcursor libxi libxss libxtst libxkbcommon libxkbcommon-x11 wayland \
  wayland-protocols libglvnd libdrm mesa alsa-lib libpulse libpipewire systemd-libs \
  dbus vulkan-headers vulkan-icd-loader
```

</details>

## Import an Xbox save

Press **Import save** in the builder and pick the `UDATA` folder, its `4d53002a`
folder or a single save. The builder signs a copy for this port, because the game
shows unsigned saves as damaged. An existing save with the same name is moved to
`save-backups`.

## Help and documentation

- [Settings and mods](docs/SETTINGS.md)
- [Online play](docs/ONLINE.md)
- [Troubleshooting and known issues](docs/TROUBLESHOOTING.md)
- [Report a bug](https://github.com/MattSG/midtown-madness-3-recomp/issues) or
  [ask a question](https://github.com/MattSG/midtown-madness-3-recomp/discussions)
- Car editor and model tools: [mm3-car-tools](https://github.com/MattSG/mm3-car-tools)

To uninstall, delete the install folder. Saves stay in `%LOCALAPPDATA%\xboxrecomp`
(Linux: `~/.local/share/xboxrecomp`), which other xboxrecomp games may share.

## Contributing

Fixes, testing and documentation are welcome, especially from Linux players.
[CONTRIBUTING.md](CONTRIBUTING.md) covers building from source, tests and pull requests.

## Legal

Unofficial and unaffiliated with Microsoft, Xbox or DICE. Midtown Madness 3 belongs
to its rights holders. Don't upload game files, disc images, generated game code,
DLC, BIOS files, keys or saves.

Project code is [GPL-3.0-only](LICENSE) (earlier revisions MIT). Third-party code keeps
its own licence, see [THIRD_PARTY.md](THIRD_PARTY.md), including work from
[lakshya16157's PC Native fork](https://github.com/lakshya16157/midtown-madness-3-PC-Native).
