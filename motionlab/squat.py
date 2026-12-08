"""Replay a validated take through the same native detector that runs live."""

import struct
import subprocess
from collections.abc import Iterable
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from .calibration import reference_streams
from .session import Event, Session
from .squat_timing import REP_END_LABEL, score_squat_timing


ROOT = Path(__file__).resolve().parents[1]
DETECTOR_SOURCES = {"squat-v1", "squat-peak-v1", "squat-peak-hold-v1"}


def as_float32(value: float) -> float:
    # SDL delivers float32. A nine-digit CSV value round-trips through float32.
    return struct.unpack("=f", struct.pack("=f", value))[0]


def read_native(
    session: Session, settings: Path, *, input_events: Iterable[Event] | None = None, trace_leg: bool = False,
) -> tuple[str, list[dict], list[dict], list[tuple[int, str]]]:
    executable = ROOT / "build" / "SquatCounter.exe"
    if not executable.exists():
        raise ValueError("build SquatCounter.exe with build.ps1 before replay")
    manual = []
    original = []
    capture_events = session.events() if input_events is None else input_events
    replay_option = "--replay-leg" if trace_leg else "--replay-stream"
    command = [str(executable), replay_option, "--config", str(settings.resolve())]
    if trace_leg and session.duration_ns is not None:
        command.extend(("--replay-end-ns", str(session.duration_ns)))
    with subprocess.Popen(
        command,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8",
    ) as child, ThreadPoolExecutor(max_workers=1) as pool:
        output = pool.submit(child.stdout.read)
        try:
            with child.stdin:
                for event in capture_events:
                    offset = event.host_time_ns - session.start_ns
                    if event.xyz is not None:
                        x, y, z = map(as_float32, event.xyz)
                        child.stdin.write(f"{offset},{event.sensor_time_ns},{event.kind[0]},{x!r},{y!r},{z!r}\n")
                    elif event.source in DETECTOR_SOURCES:
                        original.append({"offset_ns": offset, "label": event.label})
                    else:
                        manual.append((offset, event.label))
        except BrokenPipeError:
            if child.wait() == 0:
                raise ValueError("native detector closed its input early") from None
        finally:
            if not child.stdin.closed:
                child.stdin.close()
        lines = output.result().splitlines()
        if child.wait() != 0:
            raise ValueError(child.stderr.read().strip() or "native replay failed")

    header = lines[0].split(",", 1) if lines else []
    if len(header) != 2 or header[0] != "detector" or header[1] not in DETECTOR_SOURCES:
        raise ValueError("native replay did not identify its detector version; rebuild SquatCounter.exe")
    events = []
    for line in lines[1:]:
        offset, label = line.split(",", 1)
        events.append({"offset_ns": int(offset), "label": label})
    return header[1], events, original, manual


def standing_reference(session: Session, events: list[dict]) -> dict | None:
    start = None
    for event in events:
        if event["label"] == "calibration_sampling":
            start = event["offset_ns"]
        elif event["label"] == "calibration_ready" and start is not None:
            end = event["offset_ns"]
            streams = reference_streams(session, session.start_ns + start, session.start_ns + end)
            stats = {name: stream.report(end - start) for name, stream in streams.items()}
            return {
                "start_offset_ns": start, "end_offset_ns": end,
                "mean_accel_m_s2": stats["accel"]["mean_xyz"],
                "gyro_bias_rad_s": stats["gyro"]["mean_xyz"],
                "sample_counts": {name: stream["count"] for name, stream in stats.items()},
            }
    return None


def guided_counts(manual: list[tuple[int, str]], reps: list[int]) -> list[dict]:
    names = {
        "cue_one_squat": ("confirmed_one_squat", 1),
        "cue_three_squats": ("confirmed_three_squats", 3),
        "cue_controller_tilt": ("confirmed_controller_tilt", 0),
    }
    windows = []
    start = None
    for offset, label in manual:
        if label in names:
            start = (offset, label)
        elif start is not None and label == names[start[1]][0]:
            windows.append({
                "cue": start[1], "start_offset_ns": start[0], "end_offset_ns": offset,
                "prompted": names[start[1]][1], "detected": sum(start[0] <= t < offset for t in reps),
            })
            start = None
    return windows


def replay_squats(
    session: Session, settings: Path | None = None, *, trace_leg: bool = False,
    timing_window_ms: int | None = None,
) -> dict:
    snapshot = session.path / "squat.ini"
    if settings is None:
        settings = snapshot if snapshot.is_file() else ROOT / "squat.ini"
    version, events, original, manual = read_native(session, settings, trace_leg=trace_leg)
    leg_result = {}
    if trace_leg:
        leg_result = {
            "leg_events": [event for event in events if event["label"].startswith("leg_")],
            "recomp_key_events": [
                {"offset_ns": offset, "label": label} for offset, label in manual
                if label in ("recomp_key_down", "recomp_key_up")
            ],
            "recomp_focus_events": [
                {"offset_ns": offset, "label": label} for offset, label in manual
                if label in ("recomp_focus_gained", "recomp_focus_lost")
            ],
            "recomp_key_errors": [
                {"offset_ns": offset, "label": label} for offset, label in manual
                if label in ("recomp_key_down_blocked", "recomp_key_up_blocked")
            ],
        }
        events = [event for event in events if not event["label"].startswith("leg_")]
    reps = [event["offset_ns"] for event in events if event["label"] == "squat_rep"]
    actual = None
    feedback = []
    observer_marks = []
    for offset, label in manual:
        if label in ("actual_plus", REP_END_LABEL):
            actual = (actual or 0) + 1
            if label == REP_END_LABEL:
                observer_marks.append(offset)
        elif label == "actual_minus" and actual:
            actual -= 1
        elif label == "actual_zero":
            actual = 0
        elif label in ("report_missed", "report_false", "display_reset"):
            feedback.append({"offset_ns": offset, "label": label})
    report = {
        "session": session.path.name,
        "session_status": session.status,
        "detector_version": version,
        "settings": str(settings.resolve()),
        "actual": actual,
        "detected": len(reps),
        "detected_minus_actual": None if actual is None else len(reps) - actual,
        "original_detected": sum(event["label"] == "squat_rep" for event in original) if original else None,
        "live_events_match": events == original if original and settings.resolve() == snapshot.resolve() else None,
        "reported_missed": sum(event["label"] == "report_missed" for event in feedback),
        "reported_false": sum(event["label"] == "report_false" for event in feedback),
        "operator_events": feedback,
        "first_standing_reference": standing_reference(session, events),
        "guided_windows": guided_counts(manual, reps),
        "detection_events": events,
        **leg_result,
    }
    if timing_window_ms is not None:
        report["timing"] = score_squat_timing(session, observer_marks, actual, reps, timing_window_ms)
    return report
