"""Check a geometry-adapted model against a pre-frozen simulation test plan.

This does not train, choose thresholds, replace runtime geometry gates or claim
real-camera/acoustic acceptance. All held-out cases, including silence, count.
"""

import argparse
import hashlib
import json
import math
from pathlib import Path


def file_hash(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def acceptance_checks(plan: dict, metrics: dict) -> dict[str, bool]:
    targets = plan["held_out_acceptance_targets"]

    def finite(key):
        value = metrics.get(key)
        return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)

    return {
        "all_held_out_scenes_scored": metrics.get("scenes") == plan["dataset"]["test"],
        "precision": finite("precision") and metrics["precision"] >= targets["precision_minimum"],
        "recall": finite("recall") and metrics["recall"] >= targets["recall_minimum"],
        "matched_angle_p95": finite("matched_angle_p95_deg") and metrics["matched_angle_p95_deg"] <= targets["matched_angular_error_p95_maximum_degrees"],
        "silent_false_alarm_rate": finite("silent_scene_false_alarm_rate")
        and metrics.get("silent_scenes", 0) > 0
        and metrics["silent_scene_false_alarm_rate"] <= targets["silent_scene_false_alarm_fraction_maximum"],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan", required=True, type=Path)
    parser.add_argument("--dataset", required=True, type=Path)
    parser.add_argument("--export-dir", required=True, type=Path)
    parser.add_argument("--training", required=True, type=Path)
    parser.add_argument("--audit", required=True, type=Path)
    parser.add_argument("--angular", required=True, type=Path)
    parser.add_argument("--neural", required=True, type=Path)
    parser.add_argument("--challenge", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.output.exists():
        raise ValueError("Refusing to overwrite existing verification evidence")

    paths = {key: getattr(args, key) for key in ("plan", "training", "audit", "angular", "neural")}
    paths.update(metadata=args.export_dir / "fusion.json", model=args.export_dir / "fusion.onnx",
                 dataset=args.dataset / "dataset.json", manifest=args.dataset / "manifest.jsonl",
                 challenge=args.challenge / "report.json", challenge_plan=args.challenge / "plan.json",
                 challenge_status=args.challenge / "status.json")
    documents = {key: json.loads(path.read_text(encoding="utf-8")) for key, path in paths.items()
                 if key not in ("model", "manifest")}
    plan, metadata, angular = (documents[key] for key in ("plan", "metadata", "angular"))
    dataset, audit, training, neural = (documents[key] for key in ("dataset", "audit", "training", "neural"))
    challenge, challenge_plan, status = (documents[key] for key in ("challenge", "challenge_plan", "challenge_status"))
    model_hash, metadata_hash, manifest_hash = (file_hash(paths[key]) for key in ("model", "metadata", "manifest"))
    expected_cases = {row["sample_id"] for row in
                      (json.loads(line) for line in paths["manifest"].read_text(encoding="utf-8").splitlines() if line)
                      if row["split"] == "test"}
    scored_cases = [row["scene_id"] for row in angular["cases"]]
    best_validation = max(training["history"], key=lambda row: (
        row["validation"]["f1"],
        -(row["validation"]["matched_point_error_px_p95"] if row["validation"]["matched_point_error_px_p95"] is not None else float("inf")),
        -(row["validation"]["matched_point_error_px_median"] if row["validation"]["matched_point_error_px_median"] is not None else float("inf"))))
    checks = acceptance_checks(plan, angular["overall"])
    checks.update({
        "simulation_scope_explicit": metadata["domain"] == "simulation_only"
        and metadata["physical_generalization_verified"] is False,
        "frozen_model_hash": metadata["model_sha256"] == model_hash
        and neural["model_sha256"] == model_hash and challenge["model_sha256"] == model_hash,
        "frozen_metadata_hash": neural["metadata_sha256"] == metadata_hash
        and challenge["metadata_sha256"] == metadata_hash,
        "frozen_manifest_hash": angular["dataset_manifest_sha256"] == manifest_hash
        and neural["dataset_manifest_sha256"] == manifest_hash,
        "frozen_srp_producer": angular["srp_executable_sha256"] == metadata["srp_executable_sha256"]
        == challenge_plan["srp_executable_sha256"],
        "geometry_binding": angular["geometryHash"] == metadata["geometry_reference_hash"]
        == dataset["geometryHash"] == plan["geometry_canonical_sha256"]
        and metadata["geometry_coordinates_source_sha256"] == dataset["geometry_source_sha256"]
        == plan["geometry_source_sha256"]
        and challenge_plan["geometry_reference_hash"] == plan["geometry_canonical_sha256"]
        and challenge_plan["geometry_source_sha256"] == plan["geometry_source_sha256"]
        and metadata["geometry_channel_mapping_confirmed"] is True
        and metadata["geometry_axis_mapping_confirmed"] is True,
        "dataset_and_audit_complete": dataset["status"] == "complete" and audit["status"] == "passed"
        and dataset["counts"] == audit["split_counts"] == {key: plan["dataset"][key] for key in ("train", "val", "test")}
        and dataset["master_seed"] == plan["dataset"]["seed"]
        and audit["split_seed_and_content_leaks"] == 0
        and bool(audit["excluded_dataset_checks"])
        and all(row["seed_rgb_pcm_overlap"] == 0 for row in audit["excluded_dataset_checks"]),
        "training_completed_without_test_selection": len(training["history"]) == plan["training"]["epochs"]
        and [row["epoch"] for row in training["history"]] == list(range(1, plan["training"]["epochs"] + 1))
        and metadata["training_configuration"]["test_samples_used_for_training_or_selection"] == 0
        and metadata["training_configuration"]["seed"] == plan["training"]["seed"]
        and metadata["training_configuration"]["augment_visual"] is True,
        "validation_only_checkpoint_selected": metadata["training_epoch"] == best_validation["epoch"]
        and metadata["validation"] == best_validation["validation"]
        and metadata["confidence_threshold"] == best_validation["thresholds"]["confidence"]
        and metadata["active_threshold"] == best_validation["thresholds"]["activity"],
        "validation_only_thresholds_unchanged": metadata["threshold_selection"] == neural["threshold_selection"] == "val_only"
        and metadata["confidence_threshold"] == neural["confidence_threshold"] == challenge["thresholds"]["confidence"]
        and metadata["active_threshold"] == neural["active_threshold"] == challenge["thresholds"]["active"],
        "exact_test_case_set": set(scored_cases) == expected_cases
        and len(scored_cases) == len(expected_cases) == plan["dataset"]["test"] and angular["split"] == "test",
        "frozen_angular_tolerance": angular["match_tolerance_deg"] == plan["held_out_acceptance_targets"]["matching_tolerance_degrees"],
        "all_modality_ablations": set(neural["ablations"]) == {"none", "rgb_only", "srp_only", "shuffled_srp"},
        "independent_challenge_complete": status["status"] == "complete"
        and status["completed"] == challenge["sample_count"] == len(challenge["cases"]) == plan["independent_stress"]["samples"]
        and len(challenge["families"]) == plan["independent_stress"]["families"]
        and challenge_plan["master_seed"] == plan["independent_stress"]["seed"]
        and challenge["prior_overlap"] == {"seeds": 0, "rgb": 0, "pcm": 0}
        and challenge["plan_sha256"] == file_hash(paths["challenge_plan"])
        and status["report_sha256"] == file_hash(paths["challenge"]),
    })
    report = {"format": "micarray128-adaptation-acceptance-v1", "passed": all(checks.values()),
              "checks": checks, "metrics": angular["overall"], "targets": plan["held_out_acceptance_targets"],
              "model_sha256": model_hash, "training_epoch": metadata["training_epoch"],
              "confidence_threshold": metadata["confidence_threshold"], "active_threshold": metadata["active_threshold"],
              "geometry_source_sha256": metadata["geometry_coordinates_source_sha256"],
              "evidence_sha256": {key: file_hash(path) for key, path in paths.items()},
              "scope": "Independent held-out simulation acceptance only. Pressure families are disclosed separately; real-camera/acoustic acceptance is NOT certified."}
    with args.output.open("x", encoding="utf-8") as handle:
        json.dump(report, handle, ensure_ascii=False, allow_nan=False, indent=2)
    print(json.dumps({"passed": report["passed"], "checks": checks, "metrics": report["metrics"]}, allow_nan=False))
    return 0 if report["passed"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
