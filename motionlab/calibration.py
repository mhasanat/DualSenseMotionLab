"""Estimate a stationary gyro bias and a face-up accelerometer reference."""

import math

from .quality import Stream
from .session import Session


STANDARD_GRAVITY = 9.80665
SECOND = 1_000_000_000


def reference_streams(session: Session, start_ns: int, end_ns: int) -> dict[str, Stream]:
    """Collect the original accel and gyro statistics for a stationary window."""
    streams = {"accel": Stream(), "gyro": Stream()}
    for event in session.events():
        if event.kind in streams and start_ns <= event.host_time_ns <= end_ns:
            streams[event.kind].add(event)
    return streams


def calibrate(session: Session, settle_seconds: float) -> dict:
    if session.manifest.get("capture_mode") != "stationary_reference":
        raise ValueError("record this take with the recorder's --calibrate option")
    if not math.isfinite(settle_seconds) or settle_seconds < 0 or settle_seconds > 86400:
        raise ValueError("--settle-seconds must be finite and between 0 and 86400")
    if session.duration_ns is None:
        raise ValueError("stationary reference has no recorded end time")
    settle_ns = round(settle_seconds * SECOND)
    duration = session.duration_ns - settle_ns
    if duration < 2 * SECOND:
        raise ValueError("the calibration needs at least two recorded seconds after settling")

    streams = reference_streams(session, session.start_ns + settle_ns, session.start_ns + session.duration_ns)
    results = {kind: stream.report(duration) for kind, stream in streams.items()}

    issues = []
    for kind, stream in streams.items():
        stats = results[kind]
        clock = stats["host_clock"]
        if stream.first_host_ns is None or stream.last_host_ns is None or stats["count"] < 20:
            issues.append(f"{kind} has too few samples")
            continue
        if stream.last_host_ns - stream.first_host_ns < 0.8 * duration:
            issues.append(f"{kind} covers less than 80% of the analysis window")
        if stats["nonfinite_vectors"] or clock["backward_deltas"] or stats["dequeue_delay_ns"]["negative_count"]:
            issues.append(f"{kind} has invalid values or host timing")
        if (clock["max_positive_delta_ns"] or 0) > 250_000_000:
            issues.append(f"{kind} has a host event gap over 250 ms")

    acceleration = results["accel"]["mean_xyz"]
    gyro = results["gyro"]["mean_xyz"]
    face_up_degrees = None
    if acceleration is not None:
        magnitude = math.hypot(*acceleration)
        if abs(magnitude - STANDARD_GRAVITY) > 0.35:
            issues.append("mean acceleration magnitude is more than 0.35 m/s² from standard gravity")
        # The DualSense button face points along SDL +Y.
        x, y, z = acceleration
        face_up_degrees = math.degrees(math.atan2(math.hypot(x, z), y))
        if face_up_degrees > 15:
            issues.append("controller is more than 15 degrees from face up")
        if math.hypot(*results["accel"]["population_std_xyz"]) > 0.12:
            issues.append("accelerometer variation exceeds 0.12 m/s² RMS")
    if gyro is not None:
        if math.hypot(*gyro) > 0.08:
            issues.append("mean rotation exceeds 0.08 rad/s")
        if math.hypot(*results["gyro"]["population_std_xyz"]) > 0.025:
            issues.append("gyroscope variation exceeds 0.025 rad/s RMS")

    # Variance alone can miss a short bump in a long reference.
    limits = {"accel": (acceleration, 0.45), "gyro": (gyro, 0.08)}
    peak_residual = dict.fromkeys(limits)
    for event in session.events():
        if event.xyz is None or event.host_time_ns < session.start_ns + settle_ns:
            continue
        center, _ = limits[event.kind]
        if center is not None and all(math.isfinite(value) for value in event.xyz):
            peak_residual[event.kind] = max(peak_residual[event.kind] or 0, math.dist(event.xyz, center))
    for kind, (_, limit) in limits.items():
        if (peak_residual[kind] or 0) > limit:
            issues.append(f"{kind} peak deviation exceeds {limit}")

    return {
        "reference_session": session.path.name,
        "capture_source": session.manifest["source"],
        "device": session.manifest.get("device"),
        "accepted": not issues,
        "issues": issues,
        "analysis_start_offset_ns": settle_ns,
        "analysis_duration_ns": duration,
        "gyro_bias_rad_s": gyro,
        "face_up_accel_m_s2": acceleration,
        "face_up_error_degrees": face_up_degrees,
        "peak_accel_deviation_m_s2": peak_residual["accel"],
        "peak_gyro_deviation_rad_s": peak_residual["gyro"],
        "streams": results,
    }
