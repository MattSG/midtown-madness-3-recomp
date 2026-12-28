"""Build and run the street-prop model queue budget contract (no game, GPU or save needed).

Run inside `python scripts/devenv.py --shell`.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

import cc

ROOT = Path(__file__).resolve().parents[1]


def main():
    cc.require_compiler()
    with tempfile.TemporaryDirectory(prefix="mm3-prop-budget-") as folder:
        folder = Path(folder)
        shutil.copyfile(ROOT / "src/mm3_recomp_types.h", folder / "recomp_types.h")
        shutil.copyfile(ROOT / "tools/xboxrecomp/templates/runtime/recomp_types.h", folder / "recomp_base.h")
        exe = folder / f"contract{cc.exe_suffix()}"
        sources = [ROOT / "tests/mm3_prop_budget_contract.c"]
        if os.name != "nt":   # the Win32 calls the source makes, as in the game
            sources.append(ROOT / "tools/xboxrecomp/src/platform/win32_compat.c")
        subprocess.run(cc.compile_command(sources, exe,
                                          includes=[folder, ROOT / "tools/xboxrecomp/include",
                                                    ROOT / "tools/xboxrecomp/src/video", ROOT / "tools/xboxrecomp/src"],
                                          defines=["_CRT_SECURE_NO_WARNINGS"], warnings="normal"),
                       check=True, capture_output=True, text=True, cwd=folder)
        env = dict(os.environ, MM3_PROP_BUDGET="1")
        print(subprocess.run([str(exe)], env=env, check=True, capture_output=True, text=True).stdout.strip())
        env["MM3_PROP_BUDGET"] = "0"
        subprocess.run([str(exe), "disabled"], env=env, check=True, capture_output=True, text=True)
        # The same saturation contract must fail with stock thresholds.
        stock = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
        assert stock.returncode == 3 and "overflow did not shrink" in stock.stderr, stock
        print("PASS: stock fails the overflow assertion and the opt-out preserves stock ranges")


if __name__ == "__main__":
    main()
