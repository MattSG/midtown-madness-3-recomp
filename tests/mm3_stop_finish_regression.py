"""Run the never-finish mod and AI difficulty contracts."""
from pathlib import Path
import os
import subprocess
import tempfile

import cc

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / "tools/xboxrecomp"


def main():
    cc.require_compiler()
    with tempfile.TemporaryDirectory(prefix="mm3-stop-finish-") as temporary:
        folder = Path(temporary)
        for name in ("mm3_stop_finish", "mm3_ai_difficulty"):
            executable = folder / f"{name}{cc.exe_suffix()}"
            sources = [ROOT / "tests" / f"{name}_contract.c"]
            if os.name != "nt":
                sources.append(RUNTIME / "src/platform/win32_compat.c")
            subprocess.run(cc.compile_command(
                sources, executable,
                includes=[RUNTIME / "include", RUNTIME / "src", RUNTIME / "templates/runtime"],
                defines=["_CRT_SECURE_NO_WARNINGS"], std="c11",
                optimize="speed", warnings="normal", werror=True,
            ), check=True, cwd=folder)
            subprocess.run([str(executable)], check=True, cwd=folder)


if __name__ == "__main__":
    main()
