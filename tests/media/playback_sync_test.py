"""用已知的出队、提交及呈现时刻验证整曲诊断，测试无需音频设备。"""

import csv
import tempfile
import unittest
from pathlib import Path

import compare_audio_clock
import playback_sync


class ProbeComparison(unittest.TestCase):
    def test_restart_each_run(self):
        rows = [(i / 60, i / 60 + .005, i / 60 + .001) for i in range(20)]
        rows[-1] = (1., 1., 1.)
        gaps = compare_audio_clock.summarize([rows, rows], 60)
        for actual, expected in zip(gaps, [4., 1., 0.]):
            self.assertAlmostEqual(actual, expected)

    def test_reject_rewind(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "probe.csv"
            path.write_text("frame,wall,queued,player\n0,0,0,0\n1,.01,.01,.01\n"
                            "2,.02,.01,.005\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "倒退"):
                compare_audio_clock.read_run(path, 100)


class SyncTrace(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "playback.csv"
        self.frames = []
        for i in range(601):
            t = i / 60
            self.frames.append(dict(
                frame=i, wall_s=t, submit_s=t + .005, music_s=min(t, 9.5),
                dsc_s=min(t, 9.5), M=1, pose_ratio=1, pose_steps=1,
                device_s=t, submit_device_s=t + .005, duration_s=10,
                rate_hz=48000, buffer_frames=512, draw_s=t, completed=int(i == 600),
                present_status="presented", present_s=t + .025))

    def analyze(self):
        with self.path.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.DictWriter(stream, list(self.frames[0]))
            writer.writeheader()
            writer.writerows(self.frames)
        return playback_sync.summarize(playback_sync.read_trace(self.path))

    def test_display_lag_and_frozen_actor(self):
        self.frames[100].update(present_status="skipped", present_s="")
        report = self.analyze()
        self.assertEqual(report["completion"], "natural")
        self.assertEqual(report["last_minus_duration_ms"]["music_s"], -500)
        display = report["presentation"]
        self.assertEqual(display["presented_frames"], 600)
        self.assertEqual(display["present_intervals_ms"]["over_25_ms"], 1)
        self.assertEqual(report["sample_intervals_ms"]["over_25_ms"], 0)
        self.assertEqual(display["outside_device_range"], 2)
        self.assertEqual(display["presented_under_30ms"], 600)
        self.assertEqual(display["estimated_abs_under_30ms"], 598)
        delta = display["draw_minus_estimated_device_ms"]
        self.assertAlmostEqual(delta["p50"], -25)
        self.assertAlmostEqual(delta["drift"], 0)

    def test_presentation_and_audio_thresholds_are_separate(self):
        self.frames[10]["present_s"] += .010
        self.frames[20]["draw_s"] -= .010
        display = self.analyze()["presentation"]
        self.assertEqual(display["presented_under_30ms"], display["presented_frames"] - 1)
        self.assertEqual(display["estimated_abs_under_30ms"], display["estimated_frames"] - 2)

    def test_without_metal(self):
        for frame in self.frames:
            del frame["present_s"], frame["present_status"]
        self.assertNotIn("presentation", self.analyze())

    def test_invalid_or_truncated(self):
        for key, value in (("device_s", -1), ("draw_s", "nan"), ("frame", 7),
                           ("present_s", ""), ("present_status", "missing")):
            with self.subTest(key=key):
                old = self.frames[80][key]
                self.frames[80][key] = value
                with self.assertRaises(ValueError):
                    self.analyze()
                self.frames[80][key] = old
        self.frames.pop()
        with self.assertRaises(ValueError):
            self.analyze()


if __name__ == "__main__":
    unittest.main()
