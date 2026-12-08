"""Exercise the Phase 1 reader, native replay and manual scoring together."""

import csv
import json
import tempfile
import unittest
from collections.abc import Iterable
from pathlib import Path

from experiments.recomp_poll import run as replay_recomp_poll
from motionlab.session import EVENT_COLUMNS, Session
from motionlab.squat import ROOT, replay_squats
from motionlab.squat_benchmark import benchmark_squats


def write_motion_take(
    path: Path, frames: Iterable[int], duration_ns: int, markers: tuple[tuple[int, str, str], ...] = (),
) -> Session:
    """Record a smooth descent at four seconds and a rise at six seconds."""
    start = 1_000_000_000
    (path / "manifest.json").write_text(json.dumps({
        "schema_version": 1, "source": "synthetic", "start_host_ns": start, "requested_duration_ns": 0,
    }), encoding="utf-8")
    frames = tuple(frames)
    with (path / "events.csv").open("w", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(EVENT_COLUMNS)
        for i, frame in enumerate(frames):
            offset = frame * 10_000_000
            host = start + offset
            sensor_ns = 30_000_000_000 + offset
            t = frame / 100
            accel = 0
            if 4 <= t < 5:
                u = t - 4
                accel = -0.30 * 60 * u * (1 - u) * (1 - 2 * u)
            elif 6 <= t < 7:
                u = t - 6
                accel = 0.30 * 60 * u * (1 - u) * (1 - 2 * u)
            writer.writerow((2 * i, "gyro", host, host, sensor_ns, 0.01, 0, 0, "", ""))
            writer.writerow((2 * i + 1, "accel", host, host, sensor_ns, 0, 9.85 + accel, 0, "", ""))
        for i, (offset, label, source) in enumerate(markers, start=2 * len(frames)):
            host = start + offset
            writer.writerow((i, "marker", host, host, "", "", "", "", label, source))
    (path / "completion.json").write_text(json.dumps({
        "reason": "user_stop", "stop_host_ns": start + duration_ns,
        "accel_count": len(frames), "gyro_count": len(frames), "marker_count": len(markers),
    }), encoding="utf-8")
    return Session.open(path)


class SquatReplayTest(unittest.TestCase):
    def test_one_rep_then_replay_with_a_larger_minimum_drop(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            path = Path(directory)
            (path / "squat.ini").write_text("min_drop=0.12\n", encoding="utf-8")
            alternate = path / "high-threshold.ini"
            alternate.write_text("min_drop=0.49\n", encoding="utf-8-sig")
            operator_labels = (
                "actual_plus", "actual_plus", "actual_minus", "report_missed", "report_false", "display_reset",
            )
            markers = tuple((8_400_000_000 + i, label, "operator") for i, label in enumerate(operator_labels))
            session = write_motion_take(path, range(840), 8_500_000_000, markers)
            normal = replay_squats(session)
            replayed = replay_squats(session)
            strict = replay_squats(session, alternate)
            peak = replay_squats(session, ROOT / "squat-peaks.ini", trace_leg=True)
            self.assertEqual(normal, replayed)
            self.assertEqual(normal["detected"], 1)
            self.assertEqual(normal["actual"], 1)
            self.assertEqual(normal["detected_minus_actual"], 0)
            self.assertEqual(normal["reported_missed"], 1)
            self.assertEqual(normal["reported_false"], 1)
            self.assertEqual(normal["operator_events"][-1]["label"], "display_reset")
            self.assertGreater(normal["first_standing_reference"]["sample_counts"]["accel"], 100)
            self.assertEqual(strict["detected"], 0)
            self.assertEqual(strict["detected_minus_actual"], -1)
            self.assertEqual(peak["detector_version"], "squat-peak-hold-v1")
            self.assertEqual(peak["detected"], 1)
            self.assertEqual(peak["actual"], 1)
            self.assertEqual([event["label"] for event in peak["leg_events"]],
                             ["leg_crouch", "leg_upright"])
            self.assertLess(peak["leg_events"][0]["offset_ns"], 5_300_000_000)
            self.assertGreater(peak["leg_events"][1]["offset_ns"], 6_500_000_000)

            poll = replay_recomp_poll(session)
            self.assertEqual(poll["event_replay"]["detected"], 1)
            self.assertEqual([run["poll_phase_ns"] for run in poll["poll_replays"]],
                             [0, 1_000_000, 2_000_000, 3_000_000])
            self.assertEqual([run["detected"] for run in poll["poll_replays"]], [1, 1, 1, 1])

    def test_leg_release_at_stop_or_at_the_sensor_timeout(self):
        cases = (
            ("stop during hold", range(520), 5_200_000_000, 5_200_000_000),
            ("stop after a sensor stall", range(520), 5_500_000_000, 5_440_000_001),
            ("sensor returns after a gap", (*range(520), *range(600, 1000)), 10_000_000_000, 5_440_000_001),
        )
        for label, frames, duration, release in cases:
            with self.subTest(label=label), tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
                session = write_motion_take(Path(directory), frames, duration)
                report = replay_squats(session, ROOT / "squat-peaks.ini", trace_leg=True)
                events = report["leg_events"]
                self.assertEqual([event["label"] for event in events], ["leg_crouch", "leg_upright"])
                self.assertLess(events[0]["offset_ns"], release)
                self.assertEqual(events[1]["offset_ns"], release)
                self.assertEqual(report["detected"], 0)

    def test_replay_reports_focus_and_key_failures_alongside_successful_output(self):
        labels = ("recomp_focus_gained", "recomp_key_down", "recomp_key_up_blocked",
                  "recomp_key_up", "recomp_focus_lost")
        markers = tuple((8_400_000_000 + i, label, "recomp_bridge") for i, label in enumerate(labels))
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            session = write_motion_take(Path(directory), range(840), 8_500_000_000, markers)
            report = replay_squats(session, ROOT / "squat-peaks.ini", trace_leg=True)
            self.assertEqual([event["label"] for event in report["recomp_focus_events"]],
                             ["recomp_focus_gained", "recomp_focus_lost"])
            self.assertEqual([event["label"] for event in report["recomp_key_events"]],
                             ["recomp_key_down", "recomp_key_up"])
            self.assertEqual(report["recomp_key_errors"],
                             [{"offset_ns": 8_400_000_002, "label": "recomp_key_up_blocked"}])

    def test_observer_mark_sets_actual_and_annotations_can_refine_the_time(self):
        config = ROOT / "squat-peaks.ini"
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            path = Path(directory)
            marks = ((7_000_000_000, "squat_rep_end", "keyboard"),)
            session = write_motion_take(path, range(840), 8_500_000_000, marks)
            observer = replay_squats(session, config, timing_window_ms=500)
            self.assertEqual((observer["actual"], observer["detected"]), (1, 1))
            self.assertEqual(observer["timing"]["reference_source"], "observer_marks")
            pair, = observer["timing"]["matches"]
            self.assertEqual(pair["rep_end_offset_ns"], 7_000_000_000)

            (path / "annotations.csv").write_text(
                "start_ns,end_ns,label,source,notes\n"
                "1800000000,2000000000,squat_rep_end,video,Independent rep end for this test\n",
                encoding="utf-8",
            )
            annotated = replay_squats(session, config, timing_window_ms=500)
            self.assertEqual(annotated["detected_minus_actual"], 0)
            timing = annotated["timing"]
            self.assertEqual(timing["reference_source"], "annotations.csv")
            self.assertEqual(timing["matches"], [])
            self.assertEqual(timing["missed_rep_ends_ns"], [2_000_000_000])
            self.assertEqual(timing["extra_detections_ns"], [pair["detected_offset_ns"]])

    def test_timing_does_not_treat_an_end_of_take_tally_as_a_rep_time(self):
        config = ROOT / "squat-peaks.ini"
        tally = (8_400_000_000, "actual_plus", "operator")
        half_labeled = ((7_000_000_000, "squat_rep_end", "keyboard"), tally)
        no_reps = ((8_400_000_000, "actual_zero", "operator"),)
        for markers, status in (
            ((tally,), "no_timed_reference"),
            (half_labeled, "reference_count_mismatch"),
            (no_reps, "scored"),
        ):
            with self.subTest(status=status), tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
                session = write_motion_take(Path(directory), range(840), 8_500_000_000, markers)
                timing = replay_squats(session, config, timing_window_ms=500)["timing"]
                self.assertEqual(timing["status"], status)
                if status == "scored":
                    self.assertEqual(timing["reference_source"], "actual_zero")
                    self.assertEqual(len(timing["extra_detections_ns"]), 1)
                else:
                    self.assertNotIn("extra_detections_ns", timing)

    def test_benchmark_reports_comparison_saved_event_match_and_skipped_takes(self):
        config = ROOT / "squat-peaks.ini"
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as directory:
            recordings = Path(directory)
            path = recordings / "scored"
            path.mkdir()
            (path / "squat.ini").write_bytes(config.read_bytes())
            session = write_motion_take(path, range(840), 8_500_000_000)
            live = replay_squats(session)
            markers = tuple((event["offset_ns"], event["label"], live["detector_version"])
                            for event in live["detection_events"])
            prompts = (
                (4_000_000_000, "cue_one_squat", "guide"),
                (7_500_000_000, "confirmed_one_squat", "guide"),
                (8_400_000_000, "actual_plus", "operator"),
            )
            write_motion_take(path, range(840), 8_500_000_000, (*markers, *prompts))

            unfinished = recordings / "unfinished"
            unfinished.mkdir()
            (unfinished / "manifest.json").write_bytes((path / "manifest.json").read_bytes())
            invalid = recordings / "invalid"
            invalid.mkdir()
            (invalid / "manifest.json").write_text("{}", encoding="utf-8")

            report = benchmark_squats(recordings, (config,), trace_leg=True, timing_window_ms=500)
            self.assertEqual(report["summary"], {
                "replayed": 1, "skipped": 1, "errors": 1, "saved_event_matches": 1,
                "saved_event_mismatches": 0, "saved_event_unverified": 0,
            })
            scored, = report["recordings"]
            comparison, = scored["comparisons"]
            self.assertEqual(scored["actual_entered"], 1)
            self.assertTrue(scored["saved_replay"]["live_events_match"])
            self.assertTrue(comparison["calibrated"])
            self.assertEqual((comparison["detected"], comparison["leg_crouches"]), (1, 1))
            self.assertEqual(comparison["timing"]["status"], "no_timed_reference")
            window, = comparison["guided_windows"]
            self.assertEqual((window["detected"], window["leg_crouches"]), (1, 1))
            self.assertEqual(report["skipped"], [{"session": "unfinished", "status": "unfinished"}])
            self.assertEqual(report["errors"][0]["session"], "invalid")


if __name__ == "__main__":
    unittest.main()
