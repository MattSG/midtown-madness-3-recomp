"""Measure Windows game harness scenarios with PresentMon CPU/GPU timings."""

import argparse
from bisect import bisect_right
import csv
import json
import math
import re
from pathlib import Path
import statistics
import subprocess
import uuid

from run import Session


def gpu_submissions(run_dir):
    pattern = re.compile(r"\[MM3_GPU_TIMING\]\s+(\d+\.\d+)\s+(\d+\.\d+)")
    with (run_dir / "stderr.log").open(encoding="utf-8", errors="replace") as stream:
        timed = sorted((float(m[1]), float(m[2])) for line in stream if (m := pattern.search(line)))
    with (run_dir / "frames.csv").open(newline="") as stream:
        flips = [float(row["qpc_ms"]) for row in csv.DictReader(stream) if row.get("qpc_ms")]
    if not timed:
        return flips, []
    times, durations = zip(*timed)
    # A game flip can record multiple command buffers, including uploads.
    # The previous flip is the boundary for assigning those submissions.
    per_flip = []
    for previous, current in zip(flips, flips[1:]):
        start, end = bisect_right(times, previous), bisect_right(times, current)
        if end > start and current <= times[-1]:
            per_flip.append((current, sum(durations[start:end])))
    return flips, per_flip


def aggregate_graphics_engine(samples, flips, lo, hi):
    """WDDM raw RunningTime is accumulated in 100 ns units, per engine."""
    selected = [sample for sample in samples if lo <= sample["qpc_ms"] < hi]
    if len(selected) < 2:
        return None
    before, after = selected[0], selected[-1]
    old, new = before["engines"], after["engines"]
    n = bisect_right(flips, after["qpc_ms"]) - bisect_right(flips, before["qpc_ms"])
    if n <= 0 or old.keys() != new.keys() or any(new[key] < old[key] for key in old):
        return None
    total_ms = sum(new[key] - old[key] for key in old) / 10000
    return {"mean_ms_per_flip": round(total_ms / n, 3), "flips": n, "samples": len(selected)}


def summarize(path, pid, started_ms, events, windows):
    rows = []
    if path.is_file():
        with path.open(newline="", encoding="utf-8-sig") as stream:
            fields = ("CPUStartQPCTime", "CPUBusy", "GPUBusy", "CPUWait")
            for row in csv.DictReader(stream):
                if row["ProcessID"] == str(pid):
                    try:
                        values = tuple(float(row.get(key, "0") if key == "GPUBusy" else row[key]) for key in fields)
                    except (TypeError, ValueError):
                        continue
                    if all(math.isfinite(value) for value in values):
                        rows.append(values)
    flips, gpu = gpu_submissions(path.parent)
    engine_log = path.parent / "gpu-engines.jsonl"
    samples = [json.loads(line) for line in engine_log.read_text(encoding="utf-8-sig").splitlines()] if engine_log.is_file() else []
    stage_pattern = re.compile(
        r"\[SDLGPU_PROF\].*?texture (\d+\.\d+) draw (\d+\.\d+)"
        r".*?exec\(all\) (\d+\.\d+).*?qpc_ms=(\d+\.\d+)"
    )
    with (path.parent / "stderr.log").open(encoding="utf-8", errors="replace") as stream:
        stages = [tuple(float(value) for value in m.groups()) for line in stream
                  if (m := stage_pattern.search(line))]
    results = {}
    for name, step in windows:
        begin = next(row for row in events if row.get("index") == step and row["event"] == "step_begin")
        end = next(row for row in events if row.get("index") == step and row["event"] == "step_end")
        # Exclude the transition at both ends of a scenario step.
        lo = started_ms + begin["run_elapsed"] * 1000 + 250
        hi = started_ms + end["run_elapsed"] * 1000 - 250
        selected = sorted(row for row in rows if lo <= row[0] < hi)
        internal = [tick for tick in flips if lo <= tick < hi]
        if len(selected) < 10 and len(internal) < 10:
            raise RuntimeError(f"{name} has insufficient frame coverage")
        intervals = [b[0] - a[0] for a, b in zip(selected, selected[1:])]
        metrics = {"cpu_busy_ms": [row[1] for row in selected],
                   "gpu_busy_ms": [row[2] for row in selected],
                   "cpu_wait_ms": [row[3] for row in selected],
                   "frame_interval_ms": intervals,
                   "internal_flip_interval_ms": [b - a for a, b in zip(internal, internal[1:])],
                   "gpu_command_ms_per_flip": [duration for tick, duration in gpu if lo <= tick < hi]}
        results[name] = {"frames": len(selected), "step": step}
        results[name]["gpu_timestamp_flips"] = len(metrics["gpu_command_ms_per_flip"])
        results[name]["logged_flips"] = len(internal)
        if samples:
            results[name]["graphics_engine_aggregate"] = aggregate_graphics_engine(samples, flips, lo, hi)
        current_stages = [stat for stat in stages if lo + 1250 <= stat[3] <= hi]
        if current_stages:
            results[name]["renderer_stage_wall_ms"] = {
                "reports": len(current_stages),
                **{name: round(statistics.median(row[index] for row in current_stages), 3)
                   for index, name in enumerate(("texture", "inclusive_draw", "inclusive_executor"))},
            }
        for key, values in metrics.items():
            if len(values) < 10 or (key == "gpu_busy_ms" and not any(values)):
                results[name][key] = None
                continue
            results[name][key] = {
                "median": round(statistics.median(values), 3),
                "p95": round(sorted(values)[math.ceil(len(values) * .95) - 1], 3),
                "max": round(max(values), 3),
            }
    return results


def choose_night(steps):
    """Cruise options of driving.json: four rows down to Time of day, three right to Night."""
    steps[8:8] = ([{"action": "press", "buttons": "down", "after": .7}] * 4 +
                  [{"action": "press", "buttons": "right", "after": .7}] * 3 + [{"action": "capture"}])


def workload(name):
    root = Path(__file__).resolve().parent
    if name == "day":
        scenario = json.loads((root / "driving.json").read_text(encoding="utf-8"))
        steps = scenario["steps"]
        steps.insert(4, {"action": "capture"})
        for step in steps:
            if step.get("buttons") == "rt":
                step["hold_ms"] = 11000
        steps.extend([
            {"action": "wait", "seconds": 8},
            {"action": "teleport", "x": 1298.7, "z": 1167.7, "heading": 3.927},
            {"action": "wait", "seconds": 4},
            {"action": "capture"},
            {"action": "wait", "seconds": 16},
            {"action": "capture"},
        ])
        return scenario, [("menu", 3), ("driving", 15), ("montmartre", 21)]

    scenario = json.loads((root / "driving.json").read_text(encoding="utf-8"))
    choose_night(scenario["steps"])
    scenario["steps"].append({"action": "wait", "seconds": 8})
    scenario["name"] = "Paris cruise at night"
    return scenario, [("menu", 3), ("night_driving", len(scenario["steps"]) - 3)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("presentmon", "exe", "game-dir", "save-template", "output-root"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--workload", choices=("day", "night"))
    mode.add_argument("--scenario", type=Path)
    parser.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    parser.add_argument("--window", action="append", default=[], metavar="NAME:STEP",
                        help="Label and zero-based index of a measured scenario step")
    parser.add_argument("--gpu-engine", action="store_true",
                        help="Also sample the game's cumulative Windows 3D-engine running time")
    parser.add_argument("--cpu-only-etw", action="store_true",
                        help="Disable ETW GPU/display tracking for hidden runs with native GPU timestamps")
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--trace-seconds", type=int, default=90,
                        help="Bound the ETW session even if the process-exit event is missed")
    args = parser.parse_args()
    if not 5 <= args.trace_seconds <= args.timeout:
        parser.error("--trace-seconds must be between 5 and --timeout")
    if args.workload:
        scenario, windows = workload(args.workload)
    else:
        scenario = json.loads(args.scenario.read_text(encoding="utf-8"))
        windows = []
    if args.window:
        windows = [(name, int(index)) for name, index in (value.rsplit(":", 1) for value in args.window)]
    if not windows or any(not 0 <= step < len(scenario["steps"]) for _, step in windows):
        parser.error("Select at least one valid measurement step with --window")
    env = dict(value.split("=", 1) for value in args.env)
    tool = args.presentmon.resolve(strict=True)
    trace = gpu_probe = None
    trace_name = f"MM3-{uuid.uuid4().hex}"
    try:
        with Session(args.exe, args.game_dir, save_template=args.save_template,
                     output_root=args.output_root, timeout=args.timeout, env=env) as game:
            csv_path = game.run_dir / "presentmon.csv"
            pid = game.process.pid
            (game.run_dir / "benchmark-start.json").write_text(json.dumps(
                {"qpc_ms": game.started * 1000, "pid": pid, "windows": windows}, indent=2) + "\n")
            with (game.run_dir / "presentmon.log").open("wb") as log:
                etw = ["--no_track_gpu", "--no_track_display"] if args.cpu_only_etw else []
                trace = subprocess.Popen(
                    [str(tool), "--process_id", str(pid), "--session_name", trace_name,
                     "--terminate_on_proc_exit", "--timed", str(args.trace_seconds),
                     "--terminate_after_timed", "--no_console_stats", "--no_track_input",
                     "--qpc_time_ms", "--v2_metrics", "--output_file", str(csv_path), *etw],
                    stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW,
                )
                if args.gpu_engine:
                    gpu_probe = subprocess.Popen(
                        ["powershell.exe", "-NoProfile", "-File",
                         str(Path(__file__).with_name("gpu_engine_samples.ps1").resolve()),
                         str(pid), str(game.run_dir / "gpu-engines.jsonl")],
                        stdout=log, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW,
                    )
                game.run(scenario)
    finally:
        if gpu_probe:
            try:
                gpu_probe.wait(timeout=3)
            except subprocess.TimeoutExpired:
                gpu_probe.terminate()
                gpu_probe.wait(timeout=5)
        if trace:
            try:
                trace.wait(timeout=20)
            except subprocess.TimeoutExpired:
                # Some non-elevated ETW sessions miss the target-exit event.
                # Stop our uniquely named session, never the system default.
                try:
                    subprocess.run(["logman", "stop", trace_name, "-ets"],
                                   creationflags=subprocess.CREATE_NO_WINDOW, timeout=5,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                    trace.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    trace.kill()
                    trace.wait(timeout=5)
    events = [json.loads(line) for line in (game.run_dir / "events.jsonl").read_text().splitlines()]
    summary = {"run": str(game.run_dir), "presentmon_exit": trace.returncode if trace else None,
               "presentmon_csv": csv_path.is_file(), "windows": summarize(csv_path, pid, game.started * 1000, events, windows)}
    (game.run_dir / "benchmark.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
