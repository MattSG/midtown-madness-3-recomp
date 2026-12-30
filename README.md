# Midtown Madness 3 PC port (static recompilation)

[![Latest release](https://img.shields.io/github/v/release/MattSG/midtown-madness-3-recomp)](https://github.com/MattSG/midtown-madness-3-recomp/releases/latest)
[![Tests](https://github.com/MattSG/midtown-madness-3-recomp/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/MattSG/midtown-madness-3-recomp/actions/workflows/build.yml)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)

Play the original Xbox racing game **Midtown Madness 3** natively on Windows and
Linux, without an emulator: sharper, smoother, in widescreen, and with friends.

[![Promo video of the Midtown Madness 3 PC port](docs/media/promo.webp)](https://cdn.jsdelivr.net/gh/MattSG/midtown-madness-3-recomp@8a4f44f3586357e33bcf109994835a5fd7287c48/mm3-promo.mp4)

[**Watch the video**](https://cdn.jsdelivr.net/gh/MattSG/midtown-madness-3-recomp@8a4f44f3586357e33bcf109994835a5fd7287c48/mm3-promo.mp4) (54 seconds, no sound)

**No game files are included: you need a dump of your own disc.** The builder
translates it to native x64 code with [xboxrecomp](https://github.com/MattSG/xboxrecomp).
The project is experimental and AI-assisted.

## Before and after

The same spots in the port, with the original picture settings and with the graphics
options turned up:

![Eiffel Tower with original settings and enhanced: thin girders instead of jagged beams](docs/media/graphics-eiffel.jpg)
![Paris street with original settings and enhanced: sharp windows, balconies and leaves](docs/media/graphics-street.jpg)

## Features

- **Modern picture:** widescreen, up to 4x resolution, longer draw distance,
  anti-aliasing and sharper reflections, plus optional ambient occlusion, bounced
  light, sun shafts and bloom.
- **Smooth motion:** optional frame interpolation above 30 fps, while the game keeps
  its original 30 Hz physics.
- **Split screen for 2 to 4 players** in Cruise and Checkpoint races.
- **Online play for up to 64** through the game's own Xbox Live menus, with a friend
  code and no port forwarding ([experimental, source builds only for now](docs/ONLINE.md)).
- **Controllers, keyboard and mouse**, with remappable controls.
- **Mods:** bug fixes, difficulty, car damage, unlocks and cartoon graphics, each with
  its own switch.
- **Xbox saves:** import your original progress.

| Split screen for four | 64 cars online (test players) | Cartoon graphics |
|---|---|---|
| ![Four-player split screen](docs/media/split-screen.jpg) | ![Capture the Gold with 64 cars](docs/media/online-64.jpg) | ![Cartoon graphics at the Arc de Triomphe](docs/media/cartoon.jpg) |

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

In the builder, press **Import save** and pick the `UDATA` folder, its `4d53002a`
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

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io), certificate by
[SignPath Foundation](https://signpath.org). Approval is pending, so current releases are
unsigned. See the full [code signing policy](docs/CODE_SIGNING.md) for roles and privacy.

## Legal

Unofficial and unaffiliated with Microsoft, Xbox or DICE. Midtown Madness 3 belongs
to its rights holders. Don't upload game files, disc images, generated game code,
DLC, BIOS files, keys or saves.

Project code is [GPL-3.0-only](LICENSE) (earlier revisions MIT). Third-party code keeps
its own licence, see [THIRD_PARTY.md](THIRD_PARTY.md), including work from
[lakshya16157's PC Native fork](https://github.com/lakshya16157/midtown-madness-3-PC-Native).
