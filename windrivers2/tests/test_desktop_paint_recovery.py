import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

READER = Path(__file__).resolve().parents[1] / "tools" / "recover_desktop_paint.py"
sys.path.insert(0, str(READER.parent))
from recover_desktop_paint import MAX_PAIR_BYTES, recover_frames


def records(frame):
    client = f"frame={frame} client_colorref=004329CB client_guard=00532F1D\n"
    desktop = (
        f"frame={frame} client_xy=100,70 screen_xy=140,110 guard_xy=70,65 "
        "hwnd=0000000000040068 hit=0000000000040068 pid=312 observer_pid=312 "
        "owned=1 expected_argb=FFCB2943 desktop_colorref=004329CB "
        "desktop_argb=FFCB2943 desktop_guard=00532F1D expected_guard=00532F1D match=1\n"
    )
    return client.encode(), desktop.encode()


class RecoveryTest(unittest.TestCase):
    def check_recovery(self, payload, expected_ids, expected_tail):
        frames, tail = recover_frames(io.BytesIO(payload))
        self.assertEqual([frame["frame"] for frame in frames], expected_ids)
        self.assertEqual(tail, expected_tail)

    def test_complete_and_empty(self):
        self.check_recovery(b"", [], "clean")
        payload = b"".join(record for frame in range(1, 5) for record in records(frame))
        self.check_recovery(payload, [1, 2, 3, 4], "clean")
        self.check_recovery(payload.replace(b"\n", b"\r\n"), [1, 2, 3, 4], "clean")
        self.check_recovery(payload + b"f", [1, 2, 3, 4], "malformed")

    def test_every_torn_second_frame(self):
        first = b"".join(records(1))
        second = b"".join(records(2))
        for end in range(1, len(second)):
            with self.subTest(end=end):
                self.check_recovery(first + second[:end], [1], "incomplete")

    def test_malformed_order_stops_at_first_error(self):
        first = b"".join(records(1))
        client, desktop = records(2)
        for bad_pair in (desktop + client, client + records(3)[1], first,
                         b"".join(records(3)), client + b"frame=2 client_xy=0,0\n"):
            with self.subTest(bad_pair=bad_pair):
                self.check_recovery(first + bad_pair + client + desktop, [1], "malformed")

    def test_oversized_line_read_is_bounded(self):
        source = io.BytesIO(b"x" * (MAX_PAIR_BYTES * 3))
        self.assertEqual(recover_frames(source), ([], "malformed"))
        self.assertEqual(source.tell(), MAX_PAIR_BYTES + 1)

    def test_exit_status_is_independent_of_recovered_pairs(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "probe.frames"
            path.write_bytes(b"".join(records(1) + records(2)))
            run = subprocess.run([sys.executable, str(READER), str(path), "1"],
                                 capture_output=True, text=True, check=True)
        result = json.loads(run.stdout)
        self.assertEqual(result["process_status"], 1)
        self.assertEqual([frame["frame"] for frame in result["frames"]], [1, 2])
        self.assertEqual(result["tail"], "clean")


if __name__ == "__main__":
    unittest.main()
