"""Preveri casovne podatke, prenos in oba izvoza brez priklopljene opreme."""

import io
from pathlib import Path
import struct
import tempfile
import unittest
import zipfile

from capture import query_device, read_capture, read_exact
from logic_data import analyze, write_edges, write_sr, write_vcd


class SerialData:
    def __init__(self, data):
        self.data = io.BytesIO(data)
        self.written = bytearray()

    def read(self, count):
        return self.data.read(min(count, 3))

    def readline(self):
        return self.data.readline()

    def write(self, data):
        self.written.extend(data)

    def flush(self):
        pass


class CaptureTests(unittest.TestCase):
    def test_device_capabilities_and_pin_order(self):
        esp = SerialData(b"READY\nLA2 8 40000 10 1000000 0,1,2,3,6,7,10,11\n")
        info = query_device(esp)
        self.assertEqual(info, {"max_samples": 40000, "min_step_us": 10,
                               "max_step_us": 1000000, "pins": [0, 1, 2, 3, 6, 7, 10, 11]})
        self.assertEqual(esp.written, b"?")

    def test_timed_frame_preserves_irregular_sample_times(self):
        data = b"DATA2 3 10 2 15 145\n" + struct.pack("<3I", 100, 111, 135) + b"\x01\x10\x11"
        times, values, end, info = read_capture(SerialData(data), 3, 10, 0.001, True)
        self.assertEqual(times, [0, 11, 35])
        self.assertEqual(values, b"\x01\x10\x11")
        self.assertEqual(end, 45)
        self.assertEqual(info["missed_slots"], 2)

    def test_nonmonotonic_timestamps_rejected(self):
        data = b"DATA2 3 10 0 0 50\n" + struct.pack("<3I", 20, 30, 30) + b"\x00\x01\x00"
        with self.assertRaises(RuntimeError):
            read_capture(SerialData(data), 3, 10, 0.001, True)

    def test_legacy_frame_and_partial_serial_reads(self):
        times, values, end, info = read_capture(SerialData(b"READY\nDATA 4\n\x00\x01\x10\xff"), 4, 1000, 0.004, False)
        self.assertEqual(times, [0, 1000, 2000, 3000])
        self.assertEqual(values, b"\x00\x01\x10\xff")
        self.assertEqual(end, 4000)
        self.assertEqual(info["protocol"], "legacy")

    def test_incomplete_payload_rejected(self):
        with self.assertRaises(TimeoutError):
            read_exact(SerialData(b"ab"), 3, seconds=0)

    def test_analysis_excludes_initial_and_final_partial_pulses(self):
        result = analyze([0, 5, 11, 20, 25, 31, 40], bytes([1, 0, 1, 0, 1, 0, 1]), [0], ["signal"])[0]
        self.assertEqual(result["high_us"], [9, 6])
        self.assertEqual(result["low_us"], [6, 5, 9])

    def test_constant_signal_has_no_frequency(self):
        result = analyze([0, 10, 20], bytes([1, 1, 1]), [0], ["signal"])[0]
        self.assertEqual(result["edge_count"], 0)
        self.assertIsNone(result["frequency_hz"])

    def test_periodic_signal_frequency(self):
        result = analyze(list(range(0, 1200, 100)), bytes(i % 2 for i in range(12)), [0], ["clock"])[0]
        self.assertEqual(result["frequency_hz"], 5000)
        self.assertEqual(result["duty_percent"], 50)
        self.assertTrue(all(width == 100 for width in result["high_us"]))

    def test_exports_preserve_real_edge_times_and_selected_channel_order(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            times, values = [0, 7, 13, 22], bytes([0, 16, 17, 1])
            channels, names = [4, 0], ["ALPHA", "BETA"]
            write_sr(folder / "test.sr", times, values, 30, channels, names)
            write_vcd(folder / "test.vcd", times, values, 30, channels, names)
            write_edges(folder / "test.csv", times, values, channels, names)
            with zipfile.ZipFile(folder / "test.sr") as archive:
                self.assertEqual(archive.read("version"), b"2")
                self.assertIn(b"probe1=ALPHA", archive.read("metadata"))
                self.assertEqual(archive.read("logic-1-1"), b"\x00" * 7 + b"\x01" * 6 + b"\x03" * 9 + b"\x02" * 8)
            vcd = (folder / "test.vcd").read_text()
            self.assertIn("#7\n1a\n", vcd)
            self.assertIn("#13\n1b\n", vcd)
            self.assertIn("#22\n0a\n", vcd)
            self.assertTrue(vcd.endswith("#30\n"))
            self.assertIn("ALPHA,7,1", (folder / "test.csv").read_text())

    def test_sr_rejects_invalid_end_time(self):
        with tempfile.TemporaryDirectory() as temp:
            with self.assertRaises(ValueError):
                write_sr(Path(temp) / "bad.sr", [0, 10], b"\x00\x01", 5, [0], ["signal"])


if __name__ == "__main__":
    unittest.main()
