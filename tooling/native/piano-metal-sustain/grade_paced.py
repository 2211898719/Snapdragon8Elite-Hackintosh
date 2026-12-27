#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Measure completion deadlines in a strict, pixel-verified offscreen capture."""
import argparse
import csv
import json
import math
from pathlib import Path
import re

from grade import fields, require


def summarize(frames, start, hz, seconds):
    require(math.isfinite(start) and start > 0 and hz in (60, 120) and seconds > 0,
            "invalid capture timing")
    slots = seconds * hz
    samples = {"wakeup": [], "compute": [], "response": [], "slot_to_done": []}
    last_id = None
    last_slot = -1
    for row in frames:
        frame = int(row["frame"])
        require(frame >= 0 and (last_id is None or frame == last_id + 1), "invalid frame sequence")
        last_id = frame
        times = [float(row[k]) for k in (
            "cpu_begin_s", "cpu_encode_begin_s", "cpu_submit_s", "gpu_start_s",
            "gpu_end_s", "completion_callback_s")]
        begin, encode, submit, gpu_start, gpu_end, done = times
        require(all(map(math.isfinite, times)) and begin <= encode <= submit <= done
                and 0 < gpu_start < gpu_end, "invalid frame timing")
        require(row["status"] == "completed" and row["presented_s"] == ""
                and row["present_callback_s"] == "", "non-offscreen or incomplete frame")
        # Timestamps are recorded with nanosecond resolution.
        slot = math.floor((begin - start) * hz + 1e-7)
        require(last_slot < slot < slots and int(row["window"]) == int((begin - start) / 10),
                "duplicate, invalid or out-of-window slot")
        last_slot = slot
        target = start + slot / hz
        for name, value in zip(samples, (begin - target, gpu_end - gpu_start, done - begin, done - target)):
            require(value >= -1e-9, "negative interval")
            samples[name].append(max(value, 0) * 1000)
    require(0 < len(frames) <= slots, "invalid sample count")
    late = sum(x > 1000 / hz for x in samples["slot_to_done"])
    result = dict(slots=slots, frames=len(frames), missed=slots - len(frames),
                  late=late, on_time=len(frames) - late)
    for name, values in samples.items():
        values.sort()
        for q in (50, 95, 99, 100):
            rank = math.ceil(len(values) * q / 100)
            result[f"{name}_p{q}_ms"] = round(values[rank - 1], 5)
    return result


def analyze(log, frames, pin=None):
    def one(prefix):
        items = [fields(line) for line in log if line.startswith(prefix + " ")]
        require(len(items) == 1, f"missing or duplicate {prefix}")
        return items[0]

    require(not any("ERROR" in line or "plugin_error" in line for line in log), "runtime error")
    verified = [line for line in log if line.startswith("plugin_verified ")]
    if pin:
        require(re.fullmatch("[a-f0-9]{40}", pin) and verified == [
            f"plugin_verified cdhash={pin} images=1"] * 2, "wrong or unverified plug-in")
    else:
        require(not verified, "specify the expected CDHash for a pinned run")
    begin = one("METAL_SUSTAIN_BEGIN")
    pace = one("METAL_SUSTAIN_PACED")
    timer = one("METAL_SUSTAIN_TIMER")
    end = one("METAL_SUSTAIN_END")
    pixel = one("METAL_SUSTAIN_PIXELS")
    hz, seconds = int(pace["hz"]), int(begin["seconds"])
    require(timer == {"source": "dispatch", "strict": "1"}
            and begin["mode"] == "paced" and pace["target"] == "offscreen"
            and int(pace["slots"]) == hz * seconds, "invalid timer or target")
    require(end["rc"] == "0" and end["unfinished"] == end["drawable_misses"] == "0"
            and float(end["elapsed_s"]) == seconds, "incomplete capture")
    count = int(begin["width"]) * int(begin["height"])
    require(count > 0 and int(pixel["count"]) == count and pixel["replay_diff"] == "0"
            and count * .99 <= int(pixel["opaque"]) <= count
            and all(count * .01 < int(pixel[k]) <= count for k in ("varied", "changed")),
            "pixel verification failed")
    windows = [fields(line) for line in log if line.startswith("WINDOW ")]
    require(len(windows) == int(end["windows"]) == math.ceil(seconds / 10), "window count mismatch")
    counts = [0] * len(windows)
    for row in frames:
        index = int(row["window"])
        require(0 <= index < len(counts), "invalid window number")
        counts[index] += 1
    for i, window in enumerate(windows):
        require(int(window["index"]) == i and counts[i] > 0
                and all(int(window[k]) == counts[i] for k in ("submitted", "completed", "gpu_timed"))
                and all(window[k] == "0" for k in ("errors", "pending", "presented", "present_callbacks")),
                "inconsistent window counters")
    return summarize(frames, float(begin["start"]), hz, seconds)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="render log (standard error)")
    parser.add_argument("csv", type=Path, help="frame records (standard output)")
    parser.add_argument("--cdhash", help="expected executable CDHash for a pinned run")
    args = parser.parse_args()
    try:
        with args.csv.open(newline="") as source:
            stats = analyze(args.log.read_text().splitlines(), list(csv.DictReader(source)), args.cdhash)
    except (OSError, csv.Error, KeyError, TypeError, ValueError, OverflowError) as exc:
        parser.error(str(exc))
    print(json.dumps(stats, sort_keys=True))
