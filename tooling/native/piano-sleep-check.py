#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify one Piano short-press sleep/wake from an unmodified kernel log."""
import argparse
import json
import re
import sys
from pathlib import Path


def evaluate(text, timer_trial=False, key_trial=False):
    """Require a single ordered cycle. Never label an injected input as physical."""
    if timer_trial and key_trial:
        raise ValueError("select one wake source")
    trial = timer_trial or key_trial
    if re.search(r"panic\(|suspend \d+ (?:aborted|cancelled)|cmnos_assert|Fatal trap", text, re.I):
        raise ValueError("aborted cycle or system fault")
    if len(re.findall(r"PianoInput: key power down ", text)) != 1:
        raise ValueError("capture exactly one short press from display-on")
    if len(re.findall(r"piano-sleep: suspend \d+: woke after", text)) != 1:
        raise ValueError("missing or ambiguous system wake")
    pos = 0

    def expect(pattern, message):
        nonlocal pos
        m = re.compile(pattern).search(text, pos)
        if not m:
            raise ValueError(message)
        pos = m.end()
        return m

    down = expect(r"PianoInput: key power down \(PON \[10\] ([0-9A-Fa-f]{2}),", "missing PON sample")
    up = expect(r"PianoInput: key power up \(PON \[10\] ([0-9A-Fa-f]{2}),", "missing release")
    injected = "machdep.piano_input_sim" in text or "PianoInput: sim " in text or ", simulated" in text
    asserted = bool(int(down[1], 16) & 0x80)
    if int(up[1], 16) & 0x80:
        raise ValueError("PON still asserted at release")
    if trial:
        if not injected or asserted:
            raise ValueError("expected an isolated simulated press")
    elif injected or not asserted or "PianoInput: read error" in text:
        raise ValueError("no verified physical press or input read failure")
    press = expect(r"PianoPolicy: power key: short press \((\d+) ms\), display on: [^\n]*sleep now",
                   "short press was not accepted from display-on")
    if not 0 < int(press[1]) < 1500:
        raise ValueError("invalid short press duration")
    expect(r"PianoPolicy: root domain: kIOPMSleepNow \(power key\)", "no system sleep request")
    display = expect(r"PianoDpu: sleep #(\d+) entry: display-power=off [^\n]*scanout=stopped",
                     "scanout did not stop")
    entry = expect(r"piano-sleep: suspend (\d+): CPUs down to [a-z0-9]+, wake on power-key\b",
                   "no suspend with power-key wake enabled")
    guard = re.search(rf"piano-sleep: suspend {entry[1]}: samples (\d+), errors (\d+), "
                      r"test-delay (\d+) ms, released (\d+) in (\d+) ms", text[pos:])
    if guard:
        if int(guard[1]) < 2 or int(guard[2]) or int(guard[3]) != (1600 if key_trial else 0):
            raise ValueError("invalid guard samples, read errors or unexpected test configuration")
        if int(guard[4]) != int(not timer_trial) or (key_trial and not 100 <= int(guard[5]) <= 200):
            raise ValueError("missing key release or unexpected hold time")
    elif key_trial:
        raise ValueError("missing test samples")
    wake = expect(rf"piano-sleep: suspend {entry[1]}: woke after (\d+)\.(\d{{3}}) s by ([a-z-]+); (\d+) polls",
                  "no wake for this suspend")
    elapsed = int(wake[1]) * 1000 + int(wake[2])
    source = "test-key" if key_trial else "timer" if timer_trial else "power-key"
    if wake[3] != source or elapsed == 0 or int(wake[4]) < 1:
        raise ValueError("wrong wake source or empty sleep interval")
    if guard and (int(guard[1]) <= int(wake[4]) or guard.end() > wake.start() - entry.end()):
        raise ValueError("wrong sample order or poll count")
    if key_trial and not 1600 <= elapsed <= 1700:
        raise ValueError("wrong delay for test press")
    tail = text[pos:]
    if "PianoInput: wake " not in tail or ": polling again" not in tail:
        raise ValueError("input polling did not resume")
    scan = expect(rf"PianoDpu: display-scan \(wake #{display[1]}\): [^\n]*intf1\[te=1 st=1 [^\]]*hz=(\d+)\] "
                  r"intf2\[te=1 st=1 [^\]]*hz=(\d+)\]", "missing active scanout on both interfaces")
    hz = [int(scan[1]), int(scan[2])]
    # 24 frames per 200 ms sampling window, with a one-frame tolerance.
    if not all(114 <= rate <= 126 for rate in hz):
        raise ValueError("scanout outside 120 Hz tolerance")
    return dict(physical_key_verified=not trial, simulated_input=injected, held_ms=int(press[1]),
                wake=wake[3], sleep_ms=elapsed, polls=int(wake[4]), scan_hz=hz,
                samples=int(guard[1]) if guard else None, release_ms=int(guard[5]) if guard else None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--timer-trial", action="store_true",
                        help="require simulated input and a real timed suspend, no physical key claim")
    source.add_argument("--key-trial", action="store_true",
                        help="require simulated input and a test press during suspend, no physical key claim")
    args = parser.parse_args()
    try:
        result = evaluate(args.log.read_text(errors="replace"), args.timer_trial, args.key_trial)
    except (ValueError, OSError) as exc:
        print(str(exc), file=sys.stderr)
        return 1
    print(json.dumps(result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
