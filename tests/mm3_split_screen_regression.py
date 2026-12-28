"""Compile and run the split-screen hooks with synthetic guest memory."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import cc

ROOT = Path(__file__).resolve().parents[1]


def main():
    cc.require_compiler()
    with tempfile.TemporaryDirectory(prefix="mm3-split-contract-") as temporary:
        folder = Path(temporary)
        shutil.copyfile(ROOT / "src/mm3_recomp_types.h", folder / "recomp_types.h")
        shutil.copyfile(ROOT / "tools/xboxrecomp/templates/runtime/recomp_types.h", folder / "recomp_base.h")
        executable = folder / f"contract{cc.exe_suffix()}"
        command = cc.compile_command([ROOT / "tests/mm3_split_screen_contract.c"], executable,
                                     includes=[folder, ROOT / "tools/xboxrecomp/src"], std="c11", optimize="none",
                                     warnings="normal", werror=True, obj=folder / "contract.obj")
        subprocess.run(command, check=True, cwd=folder)
        subprocess.run([str(executable)], check=True, cwd=folder)


if __name__ == "__main__":
    main()

