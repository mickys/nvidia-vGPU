#!/usr/bin/env python3
"""Lifetime ambiguity controls for offline Present packet correlation."""
import importlib.util
from pathlib import Path
import unittest


path = Path(__file__).resolve().parents[1] / "tools" / "correlate_present_phase.py"
spec = importlib.util.spec_from_file_location("correlate_present_phase", path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class LiveStartTests(unittest.TestCase):
    def test_overlapping_handle_generations(self):
        first = {"qpc": 10, "context": 7, "device": 101}
        second = {"qpc": 20, "context": 7, "device": 202}
        third = {"qpc": 40, "context": 7, "device": 303}
        stops = [{"qpc": 30, "context": 7}]
        starts = [first, second, third]
        self.assertIs(module.live_start(starts, stops, 15, "context", 7), first)
        self.assertIsNone(module.live_start(starts, stops, 25, "context", 7))
        self.assertIsNone(module.live_start(starts, stops, 35, "context", 7))
        self.assertIsNone(module.live_start(starts, stops, 45, "context", 7))
        self.assertIs(module.live_start([first, third], stops, 45, "context", 7), third)
        self.assertIsNone(module.live_start([first, dict(second, qpc=10)], [],
                                             15, "context", 7))


if __name__ == "__main__":
    unittest.main()
