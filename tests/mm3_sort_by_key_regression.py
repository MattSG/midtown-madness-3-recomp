"""The renderer's sort_by_key (taken from its source) against qsort: same order, ties by index."""
from pathlib import Path
import subprocess
import tempfile

import cc

ROOT = Path(__file__).resolve().parents[1]
TEST = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
%s
typedef struct { uint32_t other; uint64_t key; } Item;
static Item items[5000];
static int cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return items[x].key < items[y].key ? -1 : items[x].key > items[y].key ? 1 : x < y ? -1 : x > y;
}
int main(void)
{
    static uint32_t a[5000], b[5000];
    uint32_t r = 1, round;
    size_t i, n;
    for (round = 0; round < 2000; round++) {
        n = round < 100 ? round : (r >> 8) %% 5000;
        for (i = 0; i < n; i++) {
            r = r * 1664525u + 1013904223u;
            items[i].key = round & 1 ? r >> 28 : (uint64_t)r << 32 | r;       /* many equal, or hardly any */
            a[i] = b[i] = (uint32_t)(n - 1 - i);
        }
        qsort(a, n, sizeof *a, cmp);
        if (!sort_by_key(b, n, &items[0].key, sizeof *items) || memcmp(a, b, n * sizeof *a)) {
            printf("FAIL: %%zu items, round %%u\n", n, round);
            return 1;
        }
    }
    puts("PASS: 2000 orders");
    return 0;
}
"""


def function(source, start):
    at = source.index(start)
    return source[at:source.index("\n}\n", at) + 3]


def main():
    cc.require_compiler()
    source = (ROOT / "src/host_sdl3/video/nv2a_sdlgpu.c").read_text(encoding="utf-8")
    code = function(source, "static void *rec_grow(") + function(source, "static int sort_by_key(")
    with tempfile.TemporaryDirectory(prefix="mm3-sort-") as folder:
        folder = Path(folder)
        (folder / "sort.c").write_text(TEST % code, encoding="utf-8")
        exe = folder / f"sort{cc.exe_suffix()}"
        subprocess.run(cc.compile_command([folder / "sort.c"], exe, std="c11", obj=folder / "sort.obj"), check=True, cwd=folder)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
