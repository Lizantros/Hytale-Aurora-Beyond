import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gpu_report import capture


class ReportTests(unittest.TestCase):
    def test_last_complete_capture(self):
        lines = """PROFILE begin 1
PROFILE frame GPU 40.00 ms over 3 passes:
PROFILE complete
PROFILE begin 2
[hook] PROFILE frame GPU 9.00 ms over 3 passes:
PROFILE    2.300 ms    2x  GI local light culling
PROFILE frame GPU 8.50 ms over 1 passes:
PROFILE complete
PROFILE frame GPU 20.00 ms over 1 passes:
PROFILE begin 2
PROFILE frame GPU 7.00 ms over 1 passes:
PROFILE aborted
PROFILE complete""".splitlines()
        self.assertEqual(capture(lines), {'Frame': [9.0, 8.5], 'GI local light culling': [2.3]})

    def test_terrain_counts(self):
        rows = capture(['PROFILE begin 1', 'PROFILE terrain draws=14 submitted=121000',
                        'PROFILE frame GPU 8.11 ms', 'PROFILE complete'])
        self.assertEqual(rows['Terrain draws'], [14])
        self.assertEqual(rows['Terrain submissions'], [121000])

    def test_reject_partial_and_aborted(self):
        for end in ([], ['PROFILE complete'], ['PROFILE aborted', 'PROFILE complete']):
            with self.assertRaises(ValueError):
                capture(['PROFILE begin 2', 'PROFILE frame GPU 10.00 ms'] + end)
        with self.assertRaises(ValueError):
            capture(['PROFILE begin 1', 'PROFILE frame GPU 10.00 ms', 'PROFILE aborted', 'PROFILE complete'])
