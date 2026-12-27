#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate stereo diagnostic tones and score PianoAudio --measure logs offline."""
import argparse
import io
import json
import math
import re
import statistics
import struct
import sys
import wave
from pathlib import Path

RATE = 48000
WINDOW = RATE // 10
BANDS = (817, 997, 1177, 1321, 1501, 1681)
SEQUENCE = (997, 1501, 997, 1501)
ROW = re.compile(r'LEVEL (\d+) rms=(\d+\.\d+) peak=(\d+) clip=(\d+)' +
                 ''.join(rf' hz{freq}=(\d+\.\d+)' for freq in BANDS))


def onset_tones():
    """Three 80 ms chimes at one second intervals, left only, no primer."""
    output = io.BytesIO()
    with wave.open(output, 'wb') as stream:
        stream.setparams((2, 2, RATE, 0, 'NONE', ''))
        data = bytearray(4 * RATE)
        count = RATE * 80 // 1000
        for i in range(count):
            gain = .19 * 32767 * min(i / 240, (count - i - 1) / 240, 1)
            sample = int(gain * math.sin(2 * math.pi * 997 * i / RATE))
            struct.pack_into('<hh', data, 4 * i, sample, 0)
        stream.writeframes(data * 3)
    return output.getvalue()


def tones(db):
    """An unscored primer then four 900 ms bursts separated by silence."""
    if db not in (14, 20, 26):
        raise ValueError('unsupported test attenuation')
    output = io.BytesIO()
    with wave.open(output, 'wb') as stream:
        stream.setparams((2, 2, RATE, 0, 'NONE', ''))

        def play(left, right, windows, amplitude):
            count = windows * WINDOW
            data = bytearray(4 * count)
            for i in range(count):
                gain = amplitude * 32767 * min(i / 480, (count - i - 1) / 480, 1)
                struct.pack_into('<hh', data, 4 * i, *(int(gain * math.sin(2 * math.pi * f * i / RATE))
                                                      for f in (left, right)))
            stream.writeframes(data)

        volume = 10 ** (-db / 20)
        play(617, 617, 7, volume * .45)
        play(0, 0, 3, 0)
        for freq in SEQUENCE:
            play(freq if freq == 997 else 0, freq if freq == 1501 else 0, 9, volume)
            play(0, 0, 3, 0)
    return output.getvalue()


def parse(text):
    lines = text.strip().splitlines()
    if len(lines) < 5:
        raise ValueError('incomplete log')
    tail = re.fullmatch(r'LEVEL_TAIL frames=(\d+) peak=(\d+) clip=(\d+)', lines[-5])
    timing = re.fullmatch(r'CAPTURE_TIMING max_gap_frames=(\d+) torn_pairs=(\d+)', lines[-4])
    summary = re.fullmatch(r'CAPTURE PASS seed=(\d+) frames=(\d+) blocks=(\d+) anchors=(\d+) '
                           r'stop_rc=0x0 unmap_ring=0x0 unmap_status=0x0', lines[-3])
    if not tail or not timing or not summary or lines[-2] != 'CONNECTION_CLOSED rc=0x0 result=0':
        raise ValueError('incomplete capture or failed cleanup')
    seed, frames, blocks, anchors = map(int, summary.groups())
    if lines[-1] != f'CAPTURE_DONE frames={frames} seed={seed}':
        raise ValueError('missing or mismatched done marker')
    residual, peak, clipped = map(int, tail.groups())
    if residual != frames % WINDOW or (not residual and peak) or clipped or peak >= 32767:
        raise ValueError('invalid or clipped final window')
    if not seed or blocks * 480 != frames or not anchors or frames // WINDOW != len(lines) - 5:
        raise ValueError('mismatched frame, period or window count')
    rows = []
    for i, line in enumerate(lines[:-5]):
        m = ROW.fullmatch(line)
        if not m or int(m[1]) != i:
            raise ValueError(f'invalid or missing window {i}')
        if int(m[4]) or int(m[3]) >= 32767:
            raise ValueError(f'clipping in window {i}')
        values = list(map(float, m.groups()[4:]))
        rms = float(m[2])
        if rms > int(m[3]) or not all(math.isfinite(x) and x <= rms * 1.01 + .02 for x in values):
            raise ValueError(f'invalid levels in window {i}')
        rows.append(dict(zip(BANDS, values)))
    return rows, dict(frames=frames, seed=seed, windows=len(rows),
                      max_gap_frames=int(timing[1]), torn_pairs=int(timing[2]), clipped=0)


def score(text):
    rows, metrics = parse(text)
    if len(rows) < 73:
        raise ValueError('expected pre-roll, four bursts and final quiet window')
    # The meter publishes ready only after 2 s. Ignore startup and base the
    # noise floor on the final 1.5 s before that marker.
    noise = {f: statistics.median(row[f] for row in rows[5:20]) for f in set(SEQUENCE)}

    def burst(i, f):
        other = 1501 if f == 997 else 997
        part = rows[i:i + 6]
        floor = max(12, 4 * noise[f])
        if any(row[f] < floor or row[f] < 2 * row[other] or
               row[f] < 1.5 * max(row[f - 180], row[f + 180]) for row in part):
            return None
        amp = statistics.median(row[f] for row in part)
        # The same tone must be quiet during an intervening gap.
        if not any(max(r[997], r[1501]) < amp / 2 for r in rows[i + 7:i + 12]):
            return None
        return dict(hz=f, window=i, rms=round(amp, 2),
                    above_floor_db=round(20 * math.log10(amp / max(1., noise[f])), 1))

    # Time of starting playback varies. The four bursts must share a
    # single onset and the known 1.2 second pitch-to-pitch interval.
    candidates = []
    for onset in range(26, len(rows) - 46):
        hits = [burst(onset + j * 12, f) for j, f in enumerate(SEQUENCE)]
        if all(hits):
            candidates.append(hits)
    if not candidates:
        raise ValueError('no complete alternating 997/1501 Hz pattern above noise')
    best = max(candidates, key=lambda seq: min(hit['above_floor_db'] for hit in seq))
    return dict(**metrics, noise=noise, bursts=best)


def score_onset(text):
    rows, metrics = parse(text)
    if len(rows) < 48:
        raise ValueError('insufficient windows for a cold start and three chimes')
    noise = statistics.median(row[997] for row in rows[5:20])
    threshold = max(7, noise * 7)
    hits = []
    for i, row in enumerate(rows[20:], 20):
        if row[997] <= max(threshold, 2 * max(row[817], row[1177], row[1501])):
            continue
        if not hits or hits[-1][-1] + 1 != i:
            hits.append([])
        hits[-1].append(i)
    # Splitting a chime across two 100 ms windows is normal. Extra events,
    # a continuous tone and a pair missing its first chime must all fail.
    if len(hits) != 3 or any(len(h) > 2 for h in hits):
        raise ValueError('expected three distinct short 997 Hz chimes')
    centers = [max(h, key=lambda i: rows[i][997]) for h in hits]
    if not (8 <= centers[1] - centers[0] <= 11 and 9 <= centers[2] - centers[1] <= 11):
        raise ValueError('unexpected spacing between chimes')
    if centers[-1] + 5 >= len(rows):
        raise ValueError('no final quiet interval')
    bands = [sum(rows[i][997] for i in h) for h in hits]
    if min(bands) < max(bands) / 3:
        raise ValueError('one chime severely attenuated')
    for i in centers:
        if not all(row[997] < threshold for row in rows[i + 2:i + 6]):
            raise ValueError('no quiet interval after chime')
    return dict(**metrics, noise=round(noise, 2), windows_997=centers,
                responses=[round(value, 2) for value in bands])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_subparsers(dest='action', required=True)
    fixture = action.add_parser('fixture')
    fixture.add_argument('output', type=Path)
    fixture.add_argument('--attenuation', type=int, choices=(14, 20, 26), default=20)
    action.add_parser('score').add_argument('report', type=Path)
    action.add_parser('onset-fixture').add_argument('output', type=Path)
    action.add_parser('onset-score').add_argument('report', type=Path)
    args = parser.parse_args()
    try:
        if args.action in ('fixture', 'onset-fixture'):
            with args.output.open('xb') as out:
                out.write(tones(args.attenuation) if args.action == 'fixture' else onset_tones())
        elif args.action == 'onset-score':
            data = score_onset(args.report.read_text())
            print(json.dumps(dict(pass_acoustic_onset=True, **data), allow_nan=False))
        else:
            data = score(args.report.read_text())
            print(json.dumps(dict(pass_acoustic_sequence=True, **data), allow_nan=False))
        return 0
    except (OSError, ValueError) as exc:
        print(f'FAIL {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
