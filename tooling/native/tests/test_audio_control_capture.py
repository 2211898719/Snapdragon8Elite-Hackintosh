#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026 Leo Zhang.
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("capture", Path(__file__).parents[1] / "check-audio-control-capture.py")
capture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(capture)

PROBE = """pid_before pid=123 rc=0
default_output phase=test status=0 device=50
control_list_read phase=test status=0 count=1
control phase=test id=52 class=0x766c6d65(vlme) base=0x6c65766c(levl) scope_status=0 scope=0x6f757470(outp) element_status=0 element=0 class_status=0 base_status=0 scalar_status=0 scalar=1 db_status=0 db=-4.529953e-06
device_volume phase=test element=0 status=0 size=4 scalar=1
virtual_main phase=test status=0 size=4 scalar=1
probe_rc=0
pid_after pid=123 rc=0
"""


class CaptureTests(unittest.TestCase):
    def test_integer_getter(self):
        for value in (0, 1, 25, 60, 100):
            self.assertEqual(capture.getter(f"{value}\ngetter_rc=0\n", value), value)

    def test_timeout_never_becomes_line_number(self):
        with self.assertRaisesRegex(capture.InvalidCapture, "TIMEOUT"):
            capture.getter("/tmp/tmo.sh: line 3: 99 Alarm clock: 14\n")
        with self.assertRaisesRegex(capture.InvalidCapture, "TIMEOUT"):
            capture.getter("60\ngetter_rc=142\n")

    def test_getter_rejects_invalid_or_unsuccessful_data(self):
        for text in ("60\n", "60\ngetter_rc=1\n", "101\ngetter_rc=0\n", "-1\ngetter_rc=0\n",
                     "line 3\ngetter_rc=0\n", "60\n50\ngetter_rc=0\n", "warning\n60\ngetter_rc=0\n"):
            with self.subTest(text=text), self.assertRaises(capture.InvalidCapture):
                capture.getter(text)

    def test_exponent_db_and_stable_pid(self):
        self.assertEqual(capture.probe(PROBE, 100), "device=50 controls=52")
        self.assertEqual(capture.identity(PROBE), "device=50 controls=52 pid=123")

    def test_probe_failures(self):
        for text in (PROBE.replace("db=-4.529953e-06", "db=nan"),
                     PROBE.replace("db=-4.529953e-06", "db=-inf"),
                     PROBE.replace("db=-4.529953e-06", "db=1"),
                     PROBE.replace("count=1", "count=1e0"),
                     PROBE.replace("probe_rc=0", "probe_rc=0\nprobe_rc=bad"),
                     PROBE.replace("scalar_status=0", "scalar_status=-1"),
                     PROBE.replace("scalar=1 db_status=0", "scalar= scalar=1 db_status=0"),
                     PROBE.replace("probe_rc=0", "probe_rc=142"),
                     PROBE.replace("pid_after pid=123", "pid_after pid=124"),
                     PROBE.replace("virtual_main phase=test status=0 size=4 scalar=1", "virtual_main phase=test status=0 size=4 scalar=0")):
            with self.subTest(text=text), self.assertRaises(capture.InvalidCapture):
                capture.identity(text)

    def test_control_ids_are_unique_positive_integers(self):
        for fields in ('', 'id=0', 'id=52.5', 'id=7 id=52'):
            with self.subTest(fields=fields), self.assertRaises(capture.InvalidCapture):
                capture.identity(PROBE.replace('id=52', fields))
        duplicate = PROBE.replace('count=1', 'count=2').replace(
            'device_volume phase=', 'control id=52 class=other\ndevice_volume phase=')
        with self.assertRaises(capture.InvalidCapture):
            capture.identity(duplicate)

    def test_datasource_imic_and_ispk_domains(self):
        out_probe = """pid_before pid=321 rc=0
default_output phase=test status=0 device=50
selected_device phase=test direction=output device=50 exact_mic_uid=0
control_list_read phase=test status=0 count=2
control phase=test id=52 class=0x766c6d65(vlme) base=0x6c65766c(levl) scope_status=0 scope=0x6f757470(outp) element_status=0 element=0 class_status=0 base_status=0 scalar_status=0 scalar=0.6 db_status=0 db=-14.4
datasource_control phase=test id=54 status=0 item=0x6973706b(ispk) base=0x736c6374(slct) scope=0x6f757470(outp)
control phase=test id=54 class=0x64737263(dsrc) base=0x736c6374(slct) scope_status=0 scope=0x6f757470(outp) element_status=0 element=0 class_status=0 base_status=0 scalar_status=2003332927 scalar=0 db_status=2003332927 db=0
device_datasource phase=test direction=output status=0 source=0x6973706b(ispk) transport_status=0 transport=0x626c746e(bltn) siri_suitability=100
device_volume phase=test element=0 status=0 size=4 scalar=0.6
virtual_main phase=test status=0 size=4 scalar=0.6
probe_rc=0
pid_after pid=321 rc=0
"""
        in_probe = """pid_before pid=321 rc=0
default_input phase=test status=0 device=61
selected_device phase=test direction=input device=61 exact_mic_uid=1
control_list_read phase=test status=0 count=2
control phase=test id=62 class=0x766c6d65(vlme) base=0x6c65766c(levl) scope_status=0 scope=0x696e7074(inpt) element_status=0 element=0 class_status=0 base_status=0 scalar_status=0 scalar=1 db_status=0 db=0
datasource_control phase=test id=64 status=0 item=0x696d6963(imic) base=0x736c6374(slct) scope=0x696e7074(inpt)
control phase=test id=64 class=0x64737263(dsrc) base=0x736c6374(slct) scope_status=0 scope=0x696e7074(inpt) element_status=0 element=0 class_status=0 base_status=0 scalar_status=2003332927 scalar=0 db_status=2003332927 db=0
device_datasource phase=test direction=input status=0 source=0x696d6963(imic) transport_status=0 transport=0x626c746e(bltn) siri_suitability=100
device_volume phase=test element=0 status=0 size=4 scalar=1
virtual_main phase=test status=0 size=4 scalar=1
probe_rc=0
pid_after pid=321 rc=0
"""
        self.assertEqual(capture.probe(out_probe, 60, require_datasource=True), "device=50 controls=52,54 domain=ispk")
        self.assertEqual(capture.identity(in_probe, require_datasource=True), "device=61 controls=62,64 domain=imic pid=321")
        with self.assertRaisesRegex(capture.InvalidCapture, "missing IOAudio2 DataSource"):
            capture.probe(PROBE, 100, require_datasource=True)
        for bad in (
            in_probe.replace("0x696d6963(imic)", "0x64737263(dsrc)"),
            in_probe.replace("0x696d6963(imic)", "0x6973706b(ispk)"),
            in_probe.replace("siri_suitability=100", "siri_suitability=1"),
            in_probe.replace("0x626c746e(bltn)", "0x76697274(virt)"),
            out_probe.replace("0x6973706b(ispk)", "0x696d6963(imic)"),
        ):
            with self.subTest(bad=bad.splitlines()[5]), self.assertRaises(capture.InvalidCapture):
                capture.probe(bad, require_datasource=True)


if __name__ == "__main__":
    unittest.main()
