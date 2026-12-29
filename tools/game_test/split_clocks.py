"""Four police cars with their sirens on: does anything run faster for being drawn once for each player?

MM3_SPLIT_AUDIT (src/mods/split_audit.c) names what moves in every view or at four times the update's step. Drawing
counts its pictures and buffers so; a step that is the update's time, or that part of a turn, is a clock and fails.
Usage: python tools/game_test/split_clocks.py [build/Release/mm3_recomp.exe] [game_files] [save folder]
"""
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.game_test import mission_win  # noqa: E402
from tools.game_test.run import Session  # noqa: E402

LINE = re.compile(r"\[SPLIT\] (view|rate) (\w+) in (\d+) of \d+: class (\w+) \+(\w+) (count|float) step (-?[\d.]+)")
DONE = re.compile(r"\[SPLIT\] done: 4 views, step ([\d.]+)")


def clocks(log):
    """The reports that are clocks, and how many times the audit has reported."""
    steps = [float(s) for s in DONE.findall(log)]
    found = set()
    for what, _, _, table, offset, kind, step in LINE.findall(log) if steps else ():
        n = abs(float(step)) / steps[-1]
        if what == "rate" or (kind == "float" and any(abs(n / unit - 1) < 0.004 for unit in (1, 2 * math.pi))):
            found.add((what, table, offset, step))
    return sorted(found), len(steps)


def main(exe=ROOT / "build/Release/mm3_recomp.exe", assets=ROOT / "game_files", save=None):
    env = dict(mission_win.ALL_MODS, MM3_UNLOCK_ALL_CARS="1", MM3_SPLIT_PLAYERS="4", RECOMP_USB_PADS="4", MM3_SPLIT_AUDIT="1")
    with Session(Path(exe).resolve(), Path(assets), save_template=save and Path(save), timeout=200, env=env) as g:
        def press(*steps):
            for button, after in steps:
                g.press(button, after=after)
        g.run({"steps": mission_win.CHECKPOINT[:4]})
        press(("down", .4), ("down", .4), ("a", 1.5), ("down", .7), ("a", 1.5), ("down", .5), ("a", 1.6), ("left", .8), ("a", 1.6), ("a", 1.6))
        for player in ("", "p2-", "p3-", "p4-"):        # three and four start from player two's car
            for _ in range(9 if player in ("", "p2-") else 0):
                g.press(player + "left", hold_ms=100, after=.32)
            press((player + "a", 1.7), (player + "a", 1.6))
        press(("black", 3), ("a", 6))
        for player in ("", "p2-", "p3-", "p4-"):
            g.press(player + "y", hold_ms=250, after=.3)
        g.wait(1)
        reported = clocks(g.log_text)[1]
        start = len(g.log_text)
        g.wait_for(lambda: clocks(g.log_text)[1] >= reported + 2, 90, "two reports of the audit")
        g.capture()
        found, _ = clocks(g.log_text[start:])
        g.result["status"] = "failed" if found else "passed"
    for line in found:
        print("runs once for each view: %s, class %s +%s, step %s" % line)
    print(("FAIL" if found else "PASS") + ": clocks in split screen; pictures in %s" % g.run_dir)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
