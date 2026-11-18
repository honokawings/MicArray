"""Acceptance thresholds must not hide missing, silent or failed test cases."""

import copy
import unittest

from verify_adaptation import acceptance_checks


class AdaptationAcceptanceTests(unittest.TestCase):
    def setUp(self):
        self.plan = {"dataset": {"test": 300}, "held_out_acceptance_targets": {
            "precision_minimum": .9, "recall_minimum": .9,
            "matched_angular_error_p95_maximum_degrees": 1,
            "silent_scene_false_alarm_fraction_maximum": .05}}
        self.metrics = {"scenes": 300, "precision": .9, "recall": .9,
                        "matched_angle_p95_deg": 1, "silent_scenes": 60,
                        "silent_scene_false_alarm_rate": .05}

    def test_exact_frozen_boundaries_pass_without_changing_plan(self):
        original = copy.deepcopy(self.plan)
        self.assertTrue(all(acceptance_checks(self.plan, self.metrics).values()))
        self.assertEqual(original, self.plan)

    def test_low_error_cannot_hide_missed_sources_or_missing_scenes(self):
        self.metrics.update(recall=.2, matched_angle_p95_deg=.01, scenes=299)
        checks = acceptance_checks(self.plan, self.metrics)
        self.assertTrue(checks["matched_angle_p95"])
        self.assertFalse(checks["recall"])
        self.assertFalse(checks["all_held_out_scenes_scored"])

    def test_silence_must_be_scored_and_false_alarms_limited(self):
        self.metrics["silent_scenes"] = 0
        self.assertFalse(acceptance_checks(self.plan, self.metrics)["silent_false_alarm_rate"])
        self.metrics.update(silent_scenes=60, silent_scene_false_alarm_rate=.050001)
        self.assertFalse(acceptance_checks(self.plan, self.metrics)["silent_false_alarm_rate"])

    def test_invalid_metrics_never_count_as_zero_error_or_perfect_detection(self):
        for key in ("precision", "recall", "matched_angle_p95_deg", "silent_scene_false_alarm_rate"):
            for value in (None, float("nan"), float("inf"), True, ".95"):
                with self.subTest(metric=key, value=value):
                    changed = self.metrics | {key: value}
                    self.assertFalse(all(acceptance_checks(self.plan, changed).values()))


if __name__ == "__main__":
    unittest.main()
