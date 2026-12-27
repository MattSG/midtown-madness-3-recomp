"""Where does the renderer thread (the push-buffer executor) spend its time?

python tools/game_test/profile_render.py --exe <exe> --game-dir <assets> --save-template <save>
    --output-root <dir> [--seconds 8] [--env KEY=VALUE ...]

Drives to the dense Montmartre viewpoint of `presentmon.py --workload day`, then samples the
thread's stack through the debug pipe's `profile-render` command (src/mods/teleport.c). Needs no
elevation. Prints functions by self time and by inclusive time; read existing samples with --read.
"""
import argparse
import collections
import json
from pathlib import Path
import time

from presentmon import choose_night
from profile_thread import symbolize
from run import Session


def summarise(path, exe, top=45):
    rows = [line.split()[1:] for line in path.read_text().splitlines() if line.startswith("stack")]
    names = {k: v.rsplit("+", 1)[0] for k, v in symbolize(exe, {r for row in rows for r in row[1:]}).items()}
    own, inclusive = collections.Counter(), collections.Counter()
    for module, *frames in rows:
        stack = [names[f] for f in frames]
        own[stack[0] if module == "exe" and stack else f"{module} <- {stack[0] if stack else '?'}"] += 1
        inclusive.update(set(stack))
    print(f"{len(rows)} samples")
    for title, counts in (("self", own), ("inclusive", inclusive)):
        print(f"--- {title}")
        for name, n in counts.most_common(top):
            print(f"  {100 * n / len(rows):5.1f}%  {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, required=True)
    for name in ("game-dir", "save-template", "output-root", "read"):
        parser.add_argument(f"--{name}", type=Path)
    parser.add_argument("--night", action="store_true", help="the same place with Time of day set to Night")
    parser.add_argument("--seconds", type=int, default=8)
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    args = parser.parse_args()
    exe = args.exe.resolve(strict=True)
    if args.read:
        return summarise(args.read, exe)
    steps = json.loads((Path(__file__).parent / "driving.json").read_text(encoding="utf-8"))["steps"]
    if args.night:
        choose_night(steps)
    steps = steps[:next(i for i, step in enumerate(steps) if step["action"] == "wait_player") + 1]
    steps += [{"action": "wait", "seconds": 4},
              {"action": "teleport", "x": 1298.7, "z": 1167.7, "heading": 3.927},
              {"action": "wait", "seconds": 6}, {"action": "capture", "timeout": 10}]
    with Session(exe, args.game_dir, save_template=args.save_template, output_root=args.output_root,
                 timeout=180, env=dict(value.split("=", 1) for value in args.env)) as game:
        game.run({"name": "montmartre-profile", "steps": steps})
        out = game.run_dir / "render-profile.txt"
        command = f"profile-render {args.seconds} {out.as_posix()}"
        if len(command) > 127:
            parser.error("--output-root is too long for the debug pipe")
        print(game.request(command), out)
        time.sleep(args.seconds + 2)
    stages = [l for l in (game.run_dir / "stderr.log").read_text(errors="replace").splitlines() if "[SDLGPU_PROF]" in l]
    print(*stages[-5:], sep="\n")
    summarise(out, exe)


if __name__ == "__main__":
    main()
