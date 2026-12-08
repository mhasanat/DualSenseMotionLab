"""Compare event replay with an idealized version of Recomp's 4 ms sensor poll."""

from collections.abc import Iterator
from operator import attrgetter

from motionlab.session import Event, Session
from motionlab.squat import ROOT, read_native


PERIOD_NS = 4_000_000
MILLISECOND_NS = 1_000_000


def poll_events(
    samples: list[Event], start_ns: int, duration_ns: int, phase_ns: int,
) -> Iterator[Event]:
    """Take the latest reading of each stream available by each poll tick."""
    source = iter(samples)
    event = next(source, None)
    latest = {}
    sequence = 0
    for tick in range(start_ns + phase_ns, start_ns + duration_ns, PERIOD_NS):
        while event is not None and event.host_time_ns <= tick:
            latest[event.kind] = event.xyz
            event = next(source, None)
        if len(latest) == 2:
            for kind, xyz in latest.items():
                yield Event(sequence, kind, tick, tick, sensor_time_ns=0, xyz=xyz)
                sequence += 1


def summarize(events: list[dict]) -> dict:
    reps = [event["offset_ns"] for event in events if event["label"] == "squat_rep"]
    return {
        "detected": len(reps),
        "rep_offsets_ns": reps,
        "calibration_retries": sum(event["label"] == "calibration_retry" for event in events),
    }


def run(session: Session) -> dict:
    duration = session.duration_ns
    if session.status != "complete" or duration is None:
        raise ValueError("the Recomp polling experiment needs a complete recording")
    settings = ROOT / "squat-peaks.ini"
    version, original, _, _ = read_native(session, settings)
    samples = sorted((event for event in session.events() if event.xyz is not None),
                     key=attrgetter("host_time_ns"))
    poll_replays = []
    for phase in range(0, PERIOD_NS, MILLISECOND_NS):
        stream = poll_events(samples, session.start_ns, duration, phase)
        _, detection, _, _ = read_native(session, settings, input_events=stream)
        poll_replays.append({"poll_phase_ns": phase, **summarize(detection)})
    return {
        "detector_version": version,
        "period_ns": PERIOD_NS,
        "event_replay": summarize(original),
        "poll_replays": poll_replays,
    }
