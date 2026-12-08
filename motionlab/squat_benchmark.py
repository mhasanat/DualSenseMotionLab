"""Replay a directory of takes and compare settings on the same sensor data."""

import csv
from collections import Counter
from collections.abc import Sequence
from dataclasses import asdict
from pathlib import Path

from .session import Session
from .squat import ROOT, replay_squats


def summarize_run(run: dict) -> dict:
    events = Counter(event["label"] for event in run["detection_events"])
    guided_windows = run["guided_windows"]
    leg_crouches = None
    if "leg_events" in run:
        starts = [event["offset_ns"] for event in run["leg_events"] if event["label"] == "leg_crouch"]
        leg_crouches = len(starts)
        guided_windows = [
            {**window, "leg_crouches": sum(window["start_offset_ns"] <= start < window["end_offset_ns"]
                                          for start in starts)}
            for window in guided_windows
        ]
    summary = {
        "settings": run["settings"],
        "detector_version": run["detector_version"],
        "calibrated": run["first_standing_reference"] is not None,
        "calibration_retries": events["calibration_retry"],
        "signal_gaps": events["signal_gap"],
        "detected": run["detected"],
        "live_events_match": run["live_events_match"],
        "leg_crouches": leg_crouches,
        "guided_windows": guided_windows,
    }
    if "timing" in run:
        summary["timing"] = run["timing"]
    return summary


def benchmark_squats(
    recordings: Path, configs: Sequence[Path] | None = None, *, trace_leg: bool = False,
    timing_window_ms: int | None = None,
) -> dict:
    settings = tuple(configs) if configs else (ROOT / "squat-peaks.ini",)
    for config in settings:
        if not config.is_file():
            raise ValueError(f"settings file does not exist: {config}")

    takes = sorted(path for path in recordings.iterdir() if (path / "manifest.json").is_file())
    if not takes:
        raise ValueError(f"no recording manifests under {recordings}")

    results, skipped, errors = [], [], []
    for path in takes:
        try:
            session = Session.open(path, allow_partial=True)
            if session.status != "complete":
                skipped.append({"session": path.name, "status": session.status})
                continue

            compare = [
                replay_squats(session, config, trace_leg=trace_leg, timing_window_ms=timing_window_ms)
                for config in settings
            ]
            saved = None
            if (path / "squat.ini").is_file():
                saved = replay_squats(session, timing_window_ms=timing_window_ms)
            reports = [asdict(note) for note in session.annotations() if note.label == "squat_session_rep_total"]
            results.append({
                "session": path.name,
                "capture_mode": session.manifest.get("capture_mode", "exercise"),
                "duration_ns": session.duration_ns,
                "actual_entered": compare[0]["actual"],
                "rep_total_annotations": reports,
                "saved_replay": summarize_run(saved) if saved else None,
                "comparisons": [summarize_run(run) for run in compare],
            })
        except (OSError, ValueError, csv.Error) as exc:
            errors.append({"session": path.name, "error": str(exc)})

    saved_matches = Counter(row["saved_replay"]["live_events_match"] for row in results if row["saved_replay"])
    return {
        "recordings_dir": str(recordings.resolve()),
        "settings": [str(config.resolve()) for config in settings],
        "summary": {
            "replayed": len(results),
            "skipped": len(skipped),
            "errors": len(errors),
            "saved_event_matches": saved_matches[True],
            "saved_event_mismatches": saved_matches[False],
            "saved_event_unverified": saved_matches[None],
        },
        "recordings": results,
        "skipped": skipped,
        "errors": errors,
    }
