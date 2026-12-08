"""Check timing matches independently of the motion detector."""

import unittest

from motionlab.squat_timing import NS_PER_MS, match_rep_ends


class RepTimingTest(unittest.TestCase):
    def test_nearby_repetitions_keep_the_maximum_number_of_matches(self):
        references = [0, 600 * NS_PER_MS]
        detections = [400 * NS_PER_MS, 1_000 * NS_PER_MS]
        report = match_rep_ends(references, detections, 500 * NS_PER_MS)

        self.assertEqual([pair["error_ms"] for pair in report["matches"]], [400, 400])
        self.assertEqual(report["missed_rep_ends_ns"], [])
        self.assertEqual(report["extra_detections_ns"], [])

    def test_equal_match_counts_choose_lowest_error_and_keep_duplicate_extras(self):
        references = [600 * NS_PER_MS, 100 * NS_PER_MS]
        detections = [625 * NS_PER_MS, 95 * NS_PER_MS, 0, 95 * NS_PER_MS]
        report = match_rep_ends(references, detections, 150 * NS_PER_MS)

        self.assertEqual([pair["error_ms"] for pair in report["matches"]], [-5, 25])
        self.assertEqual(report["extra_detections_ns"], [0, 95 * NS_PER_MS])

    def test_window_includes_its_boundary(self):
        limit = 500 * NS_PER_MS
        report = match_rep_ends([0, 4 * limit], [limit, 5 * limit + 1], limit)

        self.assertEqual([pair["error_ms"] for pair in report["matches"]], [500])
        self.assertEqual(report["missed_rep_ends_ns"], [4 * limit])
        self.assertEqual(report["extra_detections_ns"], [5 * limit + 1])
