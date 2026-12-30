"""Friend codes are cleaned before they reach the helper's command line (src/mm3_link.c)."""
from pathlib import Path
import subprocess
import tempfile

import cc

ROOT = Path(__file__).resolve().parents[1]


def main():
    cc.require_compiler()
    with tempfile.TemporaryDirectory(prefix="mm3-link-") as temporary:
        executable = Path(temporary) / f"contract{cc.exe_suffix()}"
        subprocess.run(cc.compile_command(
            [ROOT / "tests/mm3_link_code_contract.c"], executable, includes=[ROOT / "src"],
            defines=["_CRT_SECURE_NO_WARNINGS"], std="c11", optimize="none", warnings="normal",
            werror=True), check=True, cwd=temporary)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
