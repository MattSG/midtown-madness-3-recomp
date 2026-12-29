"""What linked players tell each other for the Xbox Live menus (src/mm3_live_state.c)."""
from pathlib import Path
import subprocess
import tempfile

import cc

ROOT = Path(__file__).resolve().parents[1]


def main():
    cc.require_compiler()
    with tempfile.TemporaryDirectory(prefix="mm3-live-") as temporary:
        executable = Path(temporary) / f"contract{cc.exe_suffix()}"
        subprocess.run(cc.compile_command(
            [ROOT / "tests/mm3_live_state_contract.c", ROOT / "src/mm3_live_state.c"], executable, includes=[ROOT / "src"],
            defines=["_CRT_SECURE_NO_WARNINGS"], std="c11", optimize="none", warnings="normal",
            werror=True), check=True, cwd=temporary)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
