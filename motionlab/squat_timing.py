"""Score replayed rep completions against independently marked rep ends."""

from collections.abc import Sequence

from .session import Session


REP_END_LABEL = "squat_rep_end"
DEFAULT_TIMING_WINDOW_MS = 500
NS_PER_MS = 1_000_000


def match_rep_ends(rep_ends: Sequence[int], detected: Sequence[int], tolerance_ns: int) -> dict:
    """Maximize ordered one-to-one matches, then minimize total absolute timing error."""
    references = sorted(rep_ends)
    detections = sorted(detected)
    skip_reference, skip_detection, match = range(3)
    choices = [bytearray(len(detections)) for _ in references]
    later = [(0, 0)] * (len(detections) + 1)
    for i in range(len(references) - 1, -1, -1):
        row = [(0, 0)] * (len(detections) + 1)
        for j in range(len(detections) - 1, -1, -1):
            best, choice = later[j], skip_reference
            if row[j + 1] > best:
                best, choice = row[j + 1], skip_detection
            error = abs(detections[j] - references[i])
            if error <= tolerance_ns:
                count, negative_error = later[j + 1]
                paired = (count + 1, negative_error - error)
                if paired >= best:
                    best, choice = paired, match
            row[j] = best
            choices[i][j] = choice
        later = row

    matches, misses, extras = [], [], []
    i = j = 0
    while i < len(references) and j < len(detections):
        choice = choices[i][j]
        if choice == match:
            matches.append({
                "rep_end_offset_ns": references[i],
                "detected_offset_ns": detections[j],
                "error_ms": (detections[j] - references[i]) / NS_PER_MS,
            })
            i += 1
            j += 1
        elif choice == skip_reference:
            misses.append(references[i])
            i += 1
        else:
            extras.append(detections[j])
            j += 1
    misses.extend(references[i:])
    extras.extend(detections[j:])
    return {"matches": matches, "missed_rep_ends_ns": misses, "extra_detections_ns": extras}


def score_squat_timing(
    session: Session, observer_marks: Sequence[int], actual: int | None,
    detected: Sequence[int], tolerance_ms: int,
) -> dict:
    if tolerance_ms < 0:
        raise ValueError("the timing window must be nonnegative")
    annotated = [note.end_ns for note in session.annotations() if note.label == REP_END_LABEL]
    report = {"window_ms": tolerance_ms, "actual_entered": actual}
    if annotated:
        source, references = "annotations.csv", annotated
    elif observer_marks:
        source, references = "observer_marks", observer_marks
    elif actual == 0:
        source, references = "actual_zero", []
    else:
        return {**report, "status": "no_timed_reference"}

    report.update(reference_source=source, reference_count=len(references))
    if actual is not None and len(references) != actual:
        return {**report, "status": "reference_count_mismatch", "reference_offsets_ns": sorted(references)}
    matching = match_rep_ends(references, detected, tolerance_ms * NS_PER_MS)
    return {**report, "status": "scored", **matching}
