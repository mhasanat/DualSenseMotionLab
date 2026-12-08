"""Versioned recording reader shared by the CLI and offline experiments."""

import csv
import json
import math
from dataclasses import dataclass
from pathlib import Path
from typing import Iterator


EVENT_COLUMNS = (
    "sequence", "kind", "host_time_ns", "read_time_ns", "sensor_time_ns",
    "x", "y", "z", "label", "source",
)
ANNOTATION_COLUMNS = ("start_ns", "end_ns", "label", "source", "notes")
EVENT_KINDS = ("accel", "gyro", "marker")
STOP_REASONS = {"duration", "user_stop", "window_closed", "interrupted", "disconnected", "guide_complete"}


def ns(value: object, *, csv_field: bool = False) -> int:
    if type(value) is int and 0 <= value < 2**64:
        return value
    if csv_field and isinstance(value, str) and value.isascii() and value.isdecimal():
        return ns(int(value))
    raise ValueError(f"expected an unsigned integer, got {value!r}")


def read_object(path: Path) -> dict:
    with path.open(encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        raise ValueError(f"{path.name} must contain a JSON object")
    return data


@dataclass(frozen=True, slots=True)
class Event:
    sequence: int
    kind: str
    host_time_ns: int
    read_time_ns: int
    sensor_time_ns: int | None = None
    xyz: tuple[float, float, float] | None = None
    label: str | None = None
    source: str | None = None

    @classmethod
    def from_row(cls, row: list[str]) -> "Event":
        seq, kind, host, read, sensor, x, y, z, label, source = row
        timing = (ns(seq, csv_field=True), kind, ns(host, csv_field=True), ns(read, csv_field=True))
        if kind == "marker" and label and source and not any((sensor, x, y, z)):
            return cls(*timing, label=label, source=source)
        if kind in ("accel", "gyro") and not label and not source:
            xyz = (float(x), float(y), float(z))
            if any(math.isfinite(value) and abs(value) > 3.4028235e38 for value in xyz):
                raise ValueError("sensor component is outside the float32 range")
            return cls(*timing, ns(sensor, csv_field=True), xyz)
        raise ValueError(f"invalid event fields for kind {kind!r}")


@dataclass(frozen=True, slots=True)
class Annotation:
    start_ns: int
    end_ns: int
    label: str
    source: str
    notes: str


@dataclass(frozen=True, slots=True)
class Session:
    path: Path
    manifest: dict
    completion: dict | None
    allow_partial: bool

    @classmethod
    def open(cls, path: str | Path, *, allow_partial: bool = False) -> "Session":
        path = Path(path)
        manifest = read_object(path / "manifest.json")
        if type(manifest.get("schema_version")) is not int or manifest["schema_version"] != 1:
            raise ValueError(f"unsupported schema version {manifest.get('schema_version')!r}")
        if manifest.get("source") not in ("sdl_gamepad", "synthetic"):
            raise ValueError("manifest has an unknown capture source")
        if manifest.get("capture_mode", "exercise") not in ("exercise", "stationary_reference", "guided_exercise"):
            raise ValueError("manifest has an unknown capture mode")
        start = ns(manifest.get("start_host_ns"))
        duration = ns(manifest.get("requested_duration_ns"))

        try:
            completion = read_object(path / "completion.json")
        except FileNotFoundError:
            completion = None
            if not allow_partial:
                raise ValueError("session has no completion.json; use --allow-partial to inspect it") from None
        if completion is not None:
            stop = ns(completion.get("stop_host_ns"))
            if stop < start or completion.get("reason") not in STOP_REASONS:
                raise ValueError("invalid session stop time or reason")
            if completion["reason"] == "duration" and (not duration or stop != start + duration):
                raise ValueError("timed session stop disagrees with the manifest")
            for kind in EVENT_KINDS:
                ns(completion.get(f"{kind}_count"))

        session = cls(path, manifest, completion, allow_partial)
        if session.status != "complete" and not allow_partial:
            raise ValueError(f"session status is {session.status}; use --allow-partial to inspect it")
        return session

    @property
    def start_ns(self) -> int:
        return self.manifest["start_host_ns"]

    @property
    def status(self) -> str:
        if self.completion is None:
            return "unfinished"
        if self.completion["reason"] in ("disconnected", "interrupted"):
            return self.completion["reason"]
        if not (self.completion["accel_count"] and self.completion["gyro_count"]):
            return "missing_sensor_stream"
        return "complete"

    @property
    def duration_ns(self) -> int | None:
        return self.completion["stop_host_ns"] - self.start_ns if self.completion else None

    def events(self) -> Iterator[Event]:
        """Stream original dequeue order, retaining the clock values exactly."""
        counts = dict.fromkeys(EVENT_KINDS, 0)
        limit_ns = self.manifest["requested_duration_ns"]
        duration_ns = self.duration_ns
        with (self.path / "events.csv").open(encoding="utf-8", newline="") as handle:
            header = next(csv.reader(handle, strict=True), None)
            if header != list(EVENT_COLUMNS):
                raise ValueError("invalid events.csv header")
            for sequence, line in enumerate(handle):
                if not line.endswith("\n"):
                    if self.completion is None and self.allow_partial:
                        break
                    raise ValueError(f"events.csv row {sequence + 2}: unfinished line")
                try:
                    event = Event.from_row(next(csv.reader([line], strict=True)))
                    if event.sequence != sequence:
                        raise ValueError(f"sequence {event.sequence} should be {sequence}")
                    offset = event.host_time_ns - self.start_ns
                    if offset < 0 or (limit_ns and offset >= limit_ns):
                        raise ValueError("event lies outside the capture window")
                    if duration_ns is not None and offset > duration_ns:
                        raise ValueError("event timestamp exceeds session stop")
                except (ValueError, csv.Error) as exc:
                    raise ValueError(f"events.csv row {sequence + 2}: {exc}") from exc
                counts[event.kind] += 1
                yield event
        if self.completion is not None:
            for kind, actual in counts.items():
                expected = self.completion[f"{kind}_count"]
                if expected != actual:
                    raise ValueError(f"completion lists {expected} {kind} events; read {actual}")

    def annotations(self) -> Iterator[Annotation]:
        """Read optional ground truth relative to the session's host clock origin."""
        try:
            handle = (self.path / "annotations.csv").open(encoding="utf-8-sig", newline="")
        except FileNotFoundError:
            return
        with handle:
            reader = csv.reader(handle, strict=True)
            if next(reader, None) != list(ANNOTATION_COLUMNS):
                raise ValueError("invalid annotations.csv header")
            limit = self.duration_ns
            for row in reader:
                try:
                    start, end, label, source, notes = row
                    start_ns, end_ns = ns(start, csv_field=True), ns(end, csv_field=True)
                    if not label.strip() or not source.strip() or end_ns < start_ns:
                        raise ValueError("expected an ordered interval, a label and a source")
                    if limit is not None and end_ns > limit:
                        raise ValueError("annotation ends after the session")
                except ValueError as exc:
                    raise ValueError(f"annotations.csv row {reader.line_num}: {exc}") from exc
                yield Annotation(start_ns, end_ns, label, source, notes)
