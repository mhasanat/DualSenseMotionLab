"""Inspect a take or replay it through one or more local Python algorithms."""

import argparse
import csv
import importlib.util
import json
import math
import sys
from dataclasses import asdict
from pathlib import Path

from motionlab.calibration import calibrate
from motionlab.quality import inspect
from motionlab.session import Event, Session
from motionlab.squat import replay_squats
from motionlab.squat_benchmark import benchmark_squats
from motionlab.squat_timing import DEFAULT_TIMING_WINDOW_MS


def json_event(event: Event, start_ns: int) -> dict:
    data = asdict(event)
    data["offset_ns"] = event.host_time_ns - start_ns
    if event.xyz is not None:
        # Keep the sign and distinction between infinities and NaN in valid JSON.
        data["xyz"] = [value if math.isfinite(value) else str(value) for value in event.xyz]
    return data


def run_algorithm(path: Path, session: Session, index: int) -> dict:
    spec = importlib.util.spec_from_file_location(f"motionlab_experiment_{index}", path)
    if spec is None or spec.loader is None:
        raise ValueError(f"cannot import algorithm file {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    run = getattr(module, "run", None)
    if not callable(run):
        raise ValueError(f"{path} must define run(session)")
    return {"algorithm": str(path), "result": run(session)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for name, description in (
        ("inspect", "Report timing, signal quality and session metadata as JSON"),
        ("replay", "Emit events in capture order as JSON Lines or run local Python algorithms"),
        ("calibrate", "Estimate the gyro bias and gravity vector from a stationary reference"),
        ("squat-replay", "Replay and compare results from the native squat counter"),
    ):
        command = commands.add_parser(name, help=description)
        command.add_argument("session", type=Path)
        if name != "calibrate":
            command.add_argument("--allow-partial", action="store_true",
                                 help="Include unfinished takes, interrupted takes and takes missing a stream")
    commands.choices["calibrate"].add_argument(
        "--settle-seconds", type=float, default=1, help="Exclude the initial settling time (default: 1 second)",
    )
    commands.choices["replay"].add_argument(
        "--algorithm", action="append", type=Path, default=[],
        help="Trusted Python file defining run(session). Repeat to compare algorithms.",
    )
    commands.choices["squat-replay"].add_argument(
        "--config", type=Path, help="Settings override. Defaults to the saved session settings when available.",
    )
    commands.choices["squat-replay"].add_argument(
        "--leg", action="store_true", help="Include the proposed Recomp leg pose and recorded bridge events",
    )
    benchmark = commands.add_parser("squat-benchmark", help="Compare squat settings across a directory of takes")
    benchmark.add_argument("recordings", type=Path)
    benchmark.add_argument("--config", action="append", type=Path,
                           help="Settings to compare. Repeat for multiple files. Defaults to squat-peaks.ini.")
    benchmark.add_argument("--leg", action="store_true", help="Count proposed leg crouches for peak settings")
    for command in (commands.choices["squat-replay"], benchmark):
        command.add_argument("--score-timing", nargs="?", type=int, const=DEFAULT_TIMING_WINDOW_MS,
                             metavar="WINDOW_MS", help="Match detections to timed rep-end labels, default 500 ms")
    args = parser.parse_args()
    if getattr(args, "score_timing", None) is not None and args.score_timing < 0:
        parser.error("--score-timing needs a nonnegative window in milliseconds")

    try:
        if args.command == "squat-benchmark":
            report = benchmark_squats(args.recordings, args.config, trace_leg=args.leg,
                                      timing_window_ms=args.score_timing)
            print(json.dumps(report, indent=2, allow_nan=False))
            return int(bool(report["errors"] or report["summary"]["saved_event_mismatches"]))
        session = Session.open(args.session, allow_partial=getattr(args, "allow_partial", False))
        if args.command == "inspect":
            print(json.dumps(inspect(session), indent=2, allow_nan=False))
        elif args.command == "squat-replay":
            report = replay_squats(session, args.config, trace_leg=args.leg, timing_window_ms=args.score_timing)
            print(json.dumps(report, indent=2, allow_nan=False))
        elif args.command == "calibrate":
            report = calibrate(session, args.settle_seconds)
            print(json.dumps(report, indent=2, allow_nan=False))
            return 0 if report["accepted"] else 1
        else:
            # Validate the whole recording even when an experiment consumes only a prefix.
            for _ in session.events():
                pass
            if args.algorithm:
                for _ in session.annotations():
                    pass
                results = [
                    run_algorithm(path, Session.open(session.path, allow_partial=session.allow_partial), index)
                    for index, path in enumerate(args.algorithm)
                ]
                print(json.dumps(results, indent=2, allow_nan=False))
            else:
                for event in session.events():
                    print(json.dumps(json_event(event, session.start_ns), allow_nan=False))
    except (OSError, ValueError, csv.Error) as exc:
        print(f"motionlab: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
