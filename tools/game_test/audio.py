"""Faults in a RECOMP_AUDIO_WAV capture that a listener hears.

grid_jumps: sample-to-sample steps over JUMP that fall on the voice processor's 32-sample frame grid.
Music and effects step that far now and then, anywhere; a voice whose position slips between frames
steps on the grid, again and again (heard as crackle: per-frame APU pacing with the fork's DSP thread,
about 150 in 44 s of menus). Loud, clipped sound lands some of its steps there by chance, one in FRAME, so
only a count well over that is a fault. gaps: digital silence of GAP_MS..GAP_MAX_MS cut into sound that is
audible right up to it and right after it (holes from skipped periods); sound that fades out or ends
before the next begins (dialogue, a movie's silent opening, a level load) is not one.
"""
import wave

import numpy as np

FRAME = 32          # samples per voice-processor frame
JUMP = 12000        # 16-bit step taken as a discontinuity
GAP_MS = 2
GAP_MAX_MS = 500
GAP_EDGE = 200      # peak within GAP_MS of each side of a hole
# The game starts the menu music with two packets (0.19 s) in the middle of the load before its first
# menu frame, and queues the third on that frame: a few ms late, on the Xbox too, is not our hole.
START_S = 0.25
GRID_LIMIT = 5      # more on-grid jumps than this fail a check


def read(path):
    """Left channel as int32, and the sample rate."""
    with wave.open(str(path)) as w:
        if w.getsampwidth() != 2:
            raise ValueError(f"{path}: 16-bit PCM expected")
        data = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2")
        return data[:: w.getnchannels()].astype(np.int32), w.getframerate()


def faults(samples, rate):
    step = np.abs(np.diff(samples))
    at = np.nonzero(step > JUMP)[0] + 1          # index of the sample after the step
    on_grid = int(np.count_nonzero(at % FRAME == 0))
    sound = np.nonzero(samples)[0]
    gaps = 0
    if sound.size:
        inner = samples[sound[0]: sound[-1] + 1] == 0
        edges = np.diff(np.concatenate(([0], inner.astype(np.int8), [0])))
        near = rate * GAP_MS // 1000
        for a, b in zip(np.nonzero(edges == 1)[0] + sound[0], np.nonzero(edges == -1)[0] + sound[0]):
            if a >= sound[0] + rate * START_S and near <= b - a < rate * GAP_MAX_MS // 1000:
                gaps += min(np.abs(samples[max(a - near, 0): a]).max(), np.abs(samples[b: b + near]).max()) >= GAP_EDGE
    return {"seconds": round(len(samples) / rate, 1), "jumps": int(at.size), "grid_jumps": on_grid,
            "gaps": int(gaps), "rms": round(float(np.sqrt(np.mean(samples.astype(np.float64) ** 2))), 1) if len(samples) else 0.0}


def problems(stats):
    """(status, fault) pairs for a check: crackle and holes fail; a single hole, or a capture with next to
    no sound in it, only warns (the game can cut a sound; a quiet screen can be right)."""
    out = []
    if stats["grid_jumps"] > max(GRID_LIMIT, 3 * stats["jumps"] / FRAME):
        out.append(("fail", f"{stats['grid_jumps']} jumps on the 32-sample frame grid (crackle)"))
    if stats["gaps"]:
        # One can be the game stopping a sound just before the next starts (leaving a movie).
        out.append(("fail" if stats["gaps"] > 1 else "warn", f"{stats['gaps']} silent gaps of {GAP_MS} ms or more"))
    if stats["rms"] < 50:
        out.append(("warn", f"next to no sound (rms {stats['rms']})"))
    return out
