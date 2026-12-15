"""Frame-comparison checks for the Collision GUI workload."""
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import run


def frame(red_pixels, x):
    rgb = bytearray(run.W * run.H * 3)
    for i in range(red_pixels):
        y, dx = divmod(i, 100)
        offset = ((300 + y) * run.W + x + dx) * 3
        rgb[offset:offset+3] = run.PALETTE[4]
    return bytes(rgb)


class CollisionOracleTest(unittest.TestCase):
    def run_frames(self, frames):
        frames = iter(frames)

        def await_sample(proc, seconds, what, check):
            for _ in range(5):
                value = check()
                if value is not None:
                    return value
            raise RuntimeError(f"timed out: {what}")

        with tempfile.TemporaryDirectory() as output, \
                patch.object(run, "capture", side_effect=lambda: next(frames, None)), \
                patch.object(run, "await_value", side_effect=await_sample):
            return run.collision(None, None, Path(output), 1, stock=True)

    def test_artifact_during_startup_does_not_pin_baseline(self):
        partial = frame(1325, 40)
        initial = frame(2941, 200)
        repeat = frame(2941, 200)
        moved = frame(2941, 210)
        self.assertEqual(self.run_frames([partial, initial, repeat, moved]),
                         {"red_pixels_before": 2941, "red_pixels_after": 2941})

    def test_redraw_without_motion_still_fails(self):
        partial, full = frame(1325, 40), frame(2941, 200)
        with self.assertRaisesRegex(RuntimeError, "Collision movement"):
            self.run_frames([partial, full, full, full])


if __name__ == "__main__":
    unittest.main()
