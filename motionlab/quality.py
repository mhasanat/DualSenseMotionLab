"""Descriptive measurements for choosing recordings to use in experiments."""

import math
from collections import Counter
from dataclasses import dataclass, field

from .session import Event, Session


@dataclass(slots=True)
class Distribution:
    frequencies: Counter[int] = field(default_factory=Counter)
    count: int = 0

    def add(self, value: int) -> None:
        self.frequencies[value] += 1
        self.count += 1

    def ranks(self, *ranks: int) -> tuple[int, ...]:
        ordered = iter(sorted(self.frequencies.items()))
        cumulative = 0
        result = []
        for rank in ranks:
            while cumulative < rank:
                value, count = next(ordered)
                cumulative += count
            result.append(value)
        return tuple(result)


@dataclass(slots=True)
class Clock:
    zero_is_missing: bool = False
    positive: Distribution = field(default_factory=Distribution)
    previous: int | None = None
    duplicate: int = 0
    backward: int = 0
    missing: int = 0

    def add(self, current: int) -> None:
        if self.zero_is_missing and current == 0:
            self.missing += 1
            self.previous = None
            return
        if self.previous is not None:
            delta = current - self.previous
            if delta > 0:
                self.positive.add(delta)
            elif delta == 0:
                self.duplicate += 1
            else:
                self.backward += 1
        self.previous = current

    def report(self) -> dict:
        positive = self.positive
        n = positive.count
        typical = p95 = maximum = gaps = None
        if n:
            low, high, p95, maximum = positive.ranks((n + 1) // 2, n // 2 + 1, math.ceil(n * 0.95), n)
            typical = (low + high) / 2
            gaps = sum(count for value, count in positive.frequencies.items() if value > 1.5 * typical)
        return {
            "missing_count": self.missing,
            "duplicate_deltas": self.duplicate,
            "backward_deltas": self.backward,
            "median_positive_delta_ns": typical,
            "p95_positive_delta_ns": p95,
            "max_positive_delta_ns": maximum,
            "median_interval_hz": 1e9 / typical if typical is not None else None,
            "gaps_over_1_5x_median": gaps,
        }


@dataclass(slots=True)
class Stream:
    host: Clock = field(default_factory=Clock)
    sensor: Clock = field(default_factory=lambda: Clock(zero_is_missing=True))
    delay: Distribution = field(default_factory=Distribution)
    first_host_ns: int | None = None
    last_host_ns: int | None = None
    negative_delay_count: int = 0
    nonfinite: int = 0
    finite: int = 0
    mean: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    sum_squares: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    mean_magnitude: float = 0.0

    def add(self, event: Event) -> None:
        assert event.sensor_time_ns is not None and event.xyz is not None
        if self.first_host_ns is None:
            self.first_host_ns = event.host_time_ns
        self.last_host_ns = event.host_time_ns
        self.host.add(event.host_time_ns)
        self.sensor.add(event.sensor_time_ns)
        delay = event.read_time_ns - event.host_time_ns
        self.delay.add(delay)
        self.negative_delay_count += delay < 0
        if not all(math.isfinite(value) for value in event.xyz):
            self.nonfinite += 1
            return
        self.finite += 1
        for axis, value in enumerate(event.xyz):
            delta = value - self.mean[axis]
            self.mean[axis] += delta / self.finite
            self.sum_squares[axis] += delta * (value - self.mean[axis])
        self.mean_magnitude += (math.hypot(*event.xyz) - self.mean_magnitude) / self.finite

    def report(self, duration_ns: int | None) -> dict:
        count = self.delay.count
        p50, p95, maximum = self.delay.ranks(math.ceil(count * 0.50), math.ceil(count * 0.95), count) \
            if count else (None, None, None)
        return {
            "count": count,
            "nonfinite_vectors": self.nonfinite,
            "capture_rate_hz": count * 1e9 / duration_ns if duration_ns else None,
            "host_clock": self.host.report(),
            "sensor_clock": self.sensor.report(),
            "dequeue_delay_ns": {
                "p50": p50,
                "p95": p95,
                "max": maximum,
                "negative_count": self.negative_delay_count,
            },
            "mean_xyz": self.mean if self.finite else None,
            "population_std_xyz": (
                [math.sqrt(max(value, 0.0) / self.finite) for value in self.sum_squares]
                if self.finite else None
            ),
            "mean_magnitude": self.mean_magnitude if self.finite else None,
        }


def inspect(session: Session) -> dict:
    streams = {"accel": Stream(), "gyro": Stream()}
    markers = []
    for event in session.events():
        if event.kind == "marker":
            markers.append({
                "offset_ns": event.host_time_ns - session.start_ns,
                "label": event.label,
                "source": event.source,
            })
        else:
            streams[event.kind].add(event)
    return {
        "path": str(session.path),
        "status": session.status,
        "manifest": session.manifest,
        "completion": session.completion,
        "duration_ns": session.duration_ns,
        "streams": {kind: stream.report(session.duration_ns) for kind, stream in streams.items()},
        "markers": markers,
        "annotation_count": sum(1 for _ in session.annotations()),
    }
