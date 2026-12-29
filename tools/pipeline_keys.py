"""The pipelines every machine builds before its first frame (src/host_sdl3/video/nv2a_pipe_keys.inc).

python tools/pipeline_keys.py LIST... > src/host_sdl3/video/nv2a_pipe_keys.inc

LIST: sdlgpu-pipelines-*.bin files the game kept while it was played, by default in
%LOCALAPPDATA%/xboxrecomp/ShaderCache. Only render states, nothing of the game's. Run it again when PipeKey or
the shader table (SH_*) changes: the lists must come from a build with the same ones.
"""
import struct
import sys

KEY = struct.Struct("<20B4Hif")         # PipeKey
HEADER = struct.Struct("<4sIIIQ")       # PipeListHeader


def keys(paths):
    seen = {}
    prints = set()
    for path in paths:
        data = open(path, "rb").read()
        magic, size, _, _, shaders = HEADER.unpack_from(data)
        if magic != b"SGPL" or size != KEY.size:
            raise SystemExit(f"{path}: not a list of this PipeKey")
        prints.add(shaders)
        for at in range(HEADER.size, len(data) - KEY.size + 1, KEY.size):
            seen.setdefault(KEY.unpack_from(data, at))
    if len(prints) != 1:
        raise SystemExit("the lists are of different builds")
    return list(seen)


if __name__ == "__main__":
    print("/* Made by tools/pipeline_keys.py: PipeKey, field by field. */")
    for k in keys(sys.argv[1:]):
        print("{ " + ", ".join(map(str, k[:-1])) + f", {k[-1]!r}f }},")
