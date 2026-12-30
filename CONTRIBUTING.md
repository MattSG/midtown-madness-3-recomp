# Contributing

Fixes, reviews, documentation improvements, and small cleanups are welcome.
For substantial features or architectural changes, open an issue first to
discuss the approach. Search existing issues and PRs before starting.

## Building from source

Install the [build tools](README.md#quick-start), then:

```sh
git clone --recurse-submodules https://github.com/MattSG/midtown-madness-3-recomp.git
cd midtown-madness-3-recomp
python scripts/setup.py --iso "<disc image>"
python scripts/play.py
```

On Linux use `python3`. Running `setup.py` again skips the steps that are done.
To include [play with friends](docs/ONLINE.md), install Rust and run
`cargo build --release` in `link/` before `setup.py`.

| Path | Contents |
|---|---|
| `src/`, `src/mods/` | The game's native code and its mods |
| `src/host_sdl3/` | Window, input, audio and the SDL GPU renderer |
| `scripts/` | Setup, code generation and launch |
| `builder/` | The standalone builder (Rust) |
| `link/` | The play-with-friends helper (Rust) |
| `tools/xboxrecomp` | The recompiler and Xbox runtime (submodule) |
| `tools/game_test` | [Test harness](tools/game_test/README.md) that runs the game |

Run the tests that need no game files with `tools/run_regressions.ps1 -CI`
(Linux: `tools/run_regressions.sh --ci`). See [tests/README.md](tests/README.md) for the rest.

## Submitting a pull request

1. Fork the repository and create a branch from `main`.
2. [Build from source](#building-from-source) using your
   own lawfully obtained game dump. Keep generated game code and assets local.
3. Keep the PR focused on one problem; avoid unrelated formatting or rewrites.
4. Build and test the affected behaviour locally. For gameplay changes, describe
   what you actually verified in game; a successful build alone is insufficient.
5. Open a PR against `main` explaining the problem, the change, reproduction
   steps, testing performed, and any limitations or untested behaviour. Link the
   relevant issue if there is one. Draft PRs are welcome for unfinished work.

For performance changes, include comparable before/after measurements with the
same scene, settings, and hardware. Documentation-only changes need no game build.
GitHub Actions packages the standalone builder, runs its unit tests and runs the asset-free contract tests
(`tools/run_regressions.ps1 -CI`), plus a guard that no game assets are tracked. It never builds or runs the game
or anything translated from it: that needs private game files and is copyrighted. Tests that need generated
code are listed in `tests/needs_generated.txt`; run them locally (see [tests/README.md](tests/README.md)) and
include those results in your PR.

AI-assisted contributions are welcome. Review and understand the code you submit,
check its provenance, and describe your testing. Do not claim tests you did not run.

## Reporting bugs

Include the builder release or commit, operating system, CPU/GPU, relevant settings, steps to reproduce,
expected and actual behaviour, and relevant logs. Remove personal data and secrets
from logs before posting. State whether the problem is reproducible.

## What you may submit

Follow the [copyright and upload restrictions](README.md#legal).
Do not upload game code, generated translations, game assets, disc images, DLC,
proprietary SDK files, firmware, keys, private saves, or unauthorised download links.
These restrictions also apply to issue and PR attachments and build artifacts.

Submit only material you created or have permission to contribute under the
applicable licence. Original project contributions use
[GPL-3.0-only](LICENSE); third-party components retain their own licences and
notices. Identify any third-party code you introduce and its source and licence.

The runtime in `tools/xboxrecomp` is our
[MattSG/xboxrecomp fork](https://github.com/MattSG/xboxrecomp): the latest
[sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp) plus one
scoped, game-agnostic commit per change, so each can be offered upstream. It
retains its own licence and [contribution guide](tools/xboxrecomp/CONTRIBUTING.md),
and includes AI-written code; review and test it with the same care.

Runtime changes go to the fork as their own commits and are picked up here by
moving the `tools/xboxrecomp` gitlink. Keep it pointing at a published commit.
Nothing that names this game belongs in the fork; MM3 behaviour goes in
`src/mods` through the runtime's generic hooks.

Car Workshop defaults are tracked in `tools/car-tools/car-mods/cars.json`; personal model
selections and tuning belong in the ignored `cars.local.json`. Game assets,
prepared model packages and extracted import sources remain local. Tests using
optional fixtures or an independent decoder must report missing coverage as
skipped, not as verified game or imported-model behavior.
