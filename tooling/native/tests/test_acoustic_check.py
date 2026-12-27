#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline tests for the numeric PianoAudio meter and stereo stimulus."""
import io
from pathlib import Path
import runpy
import struct
import unittest
import wave

CHECK = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'piano-acoustic-check.py'))
SCORE = CHECK['score']
TONES = CHECK['tones']


def report(tones=(997, 1501, 997, 1501), spacing=12, length=9, other=2, adjacent=2, noise=2):
    lines = []
    for window in range(105):
        levels = {f: noise for f in CHECK['BANDS']}
        pos, phase = divmod(window - 38, spacing)
        if 0 <= pos < len(tones) and phase < length:
            f = tones[pos]
            levels[f] = 110
            levels[f - 180] = adjacent
            levels[1501 if f == 997 else 997] = other
        row = f'LEVEL {window} rms=230.50 peak=1600 clip=0'
        lines.append(row + ''.join(f' hz{freq}={value}.00' for freq, value in levels.items()))
    lines += ['LEVEL_TAIL frames=960 peak=402 clip=0',
              'CAPTURE_TIMING max_gap_frames=720 torn_pairs=0',
              'CAPTURE PASS seed=4 frames=504960 blocks=1052 anchors=66 '
              'stop_rc=0x0 unmap_ring=0x0 unmap_status=0x0',
              'CONNECTION_CLOSED rc=0x0 result=0',
              'CAPTURE_DONE frames=504960 seed=4']
    return '\n'.join(lines) + '\n'


class AcousticCheck(unittest.TestCase):
    def test_onset(self):
        with wave.open(io.BytesIO(CHECK['onset_tones']()), 'rb') as source:
            self.assertEqual(source.getparams()[:4], (2, 2, 48000, 144000))
            for _ in range(3):
                samples = list(struct.iter_unpack('<hh', source.readframes(3840)))
                self.assertGreater(max(abs(s[0]) for s in samples), 6000)
                self.assertFalse(any(s[1] for s in samples))
                self.assertFalse(any(source.readframes(44160)))
        run = CHECK['score_onset']
        for length in (1, 2):
            self.assertEqual(run(report((997,) * 3, 10, length))['windows_997'], [38, 48, 58])
        for bad in [report((997,) * 2, 10, 1), report((997,) * 4, 10, 1),
                    report((997,) * 3, 10, 3), report((997,) * 3, 10, 1, noise=40),
                    report((997,) * 3, 8, 1), report((997, 1501, 997), 10, 1)]:
            with self.assertRaises(ValueError):
                run(bad)

    def test_sequence(self):
        metrics = SCORE(report())
        self.assertEqual(metrics['frames'], 504960)
        self.assertEqual(metrics['clipped'], 0)
        self.assertEqual([x['hz'] for x in metrics['bursts']], [997, 1501, 997, 1501])

    def test_reject_other_sequences(self):
        for change in [dict(tones=()), dict(tones=(997, 1501)), dict(tones=(997,) * 4),
                       dict(tones=(1501, 997) * 2), dict(spacing=10), dict(spacing=14),
                       dict(length=5), dict(length=12), dict(noise=36), dict(other=86),
                       dict(adjacent=99)]:
            with self.subTest(change=change), self.assertRaises(ValueError):
                SCORE(report(**change))

    def test_reject_incomplete_or_clipped(self):
        for old, new in [('LEVEL 18 ', 'LEVEL 19 '), ('LEVEL_TAIL ', ''),
                         ('frames=960', 'frames=480'), ('peak=402', 'peak=32767'),
                         ('peak=402 clip=0', 'peak=402 clip=1'), ('peak=1600', 'peak=32768'),
                         ('clip=0', 'clip=3'), ('rms=230.50', 'rms=0.00'),
                         ('hz997=2.00', 'hz997=2000.00'), ('seed=4', 'seed=0'),
                         ('anchors=66', 'anchors=0'), ('stop_rc=0x0', 'stop_rc=0xa'),
                         ('blocks=1052', 'blocks=1051'), ('CONNECTION_CLOSED', 'FAIL'),
                         ('CAPTURE_DONE frames=504960', 'CAPTURE_DONE frames=504480')]:
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                SCORE(report().replace(old, new, 1))

    def test_stereo_fixture(self):
        with self.assertRaises(ValueError):
            TONES(0)
        for db in (14, 20, 26):
            with wave.open(io.BytesIO(TONES(db)), 'rb') as source:
                self.assertEqual(source.getparams()[:4], (2, 2, 48000, 278400))
                source.setpos(48000)
                for channel in (0, 1, 0, 1):
                    samples = list(struct.iter_unpack('<hh', source.readframes(43200)))
                    peak = max(abs(s[channel]) for s in samples)
                    self.assertAlmostEqual(peak, 32767 * 10 ** (-db / 20), delta=2)
                    self.assertFalse(any(s[1 - channel] for s in samples))
                    self.assertFalse(any(source.readframes(14400)))


if __name__ == '__main__':
    unittest.main()
