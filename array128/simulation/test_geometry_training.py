"""PCB geometry binding from propagation through training/export contracts."""

import copy
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

import numpy as np

from scene_model import (canonical_hash, geometry_document, geometry_points,
                         make_scene, scene_input, synthesize_audio)
from stress_scenarios import make_challenge, make_plan
from audit_dataset import audit
from array128.fusion.export import geometry_metadata, srp_settings_metadata
from array128.fusion.data import FusionDataset, augment_training_rgb


PCB_GEOMETRY = Path(__file__).resolve().parents[1] / "geometry" / "geometry_pcb1_2026_10_08.json"


class PcbGeometryTrainingTests(unittest.TestCase):
    def test_explicit_pcb_geometry_keeps_absolute_channel_coordinates(self):
        geometry = geometry_document(PCB_GEOMETRY)
        points = geometry_points(geometry)
        self.assertEqual(points.shape, (128, 3))
        np.testing.assert_array_equal(points[0], [-.02077, -.041903, 0])
        np.testing.assert_array_equal(points[127], [-.19862, -.012417, 0])
        self.assertTrue(geometry["metadata"]["channel_mapping_confirmed"])
        self.assertTrue(geometry["metadata"]["axis_mapping_confirmed"])
        self.assertFalse(np.array_equal(points, geometry_points()))

    def test_explicit_geometry_rejects_unsafe_or_ambiguous_tables(self):
        original = json.loads(PCB_GEOMETRY.read_text(encoding="utf-8"))
        cases = []
        for axis_value in (True, "0.1", float("nan"), 2.01):
            changed = copy.deepcopy(original)
            changed["microphones"][0]["x"] = axis_value
            cases.append(changed)
        changed = copy.deepcopy(original)
        changed["microphones"][0]["channel"] = True
        cases.append(changed)
        changed = copy.deepcopy(original)
        changed["microphones"][0]["channel"] = 1
        cases.append(changed)
        changed = copy.deepcopy(original)
        changed["units"] = "mm"
        cases.append(changed)
        changed = copy.deepcopy(original)
        for point in changed["microphones"]:
            point.update(x=point["channel"] * .001, y=0, z=0)
        cases.append(changed)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "invalid.json"
            for document in cases:
                path.write_text(json.dumps(document), encoding="utf-8")
                with self.subTest(document=document["microphones"][0]):
                    with self.assertRaises(ValueError):
                        geometry_document(path)

    def test_pcm_and_actual_srp_input_share_pcb_geometry(self):
        geometry = geometry_document(PCB_GEOMETRY)
        digest = hashlib.sha256(PCB_GEOMETRY.read_bytes()).hexdigest()
        scene = make_scene("train", 1, 12820261022, geometry=geometry, geometry_source_sha256=digest)
        audio = synthesize_audio(scene)
        np.testing.assert_array_equal(audio, synthesize_audio(scene, geometry_points(geometry)))
        self.assertFalse(np.array_equal(audio, synthesize_audio(scene, geometry_points())))
        self.assertEqual(scene_input(scene, "audio.f32")["geometry"], geometry)
        self.assertEqual(scene["geometry_source_sha256"], digest)
        self.assertTrue(scene["geometry_channel_mapping_confirmed"])

    def test_export_binds_frozen_pcb_source_and_rejects_mutation(self):
        geometry = geometry_document(PCB_GEOMETRY)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "geometry.json"
            path.write_bytes(PCB_GEOMETRY.read_bytes())
            provenance = {"geometry_source_file": path.name,
                          "geometry_source_sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                          "geometryHash": canonical_hash(geometry)}
            result = geometry_metadata(directory, provenance)
            np.testing.assert_array_equal(result["geometry_coordinates_m"], geometry_points(geometry))
            self.assertTrue(result["geometry_channel_mapping_confirmed"])
            self.assertTrue(result["geometry_axis_mapping_confirmed"])
            path.write_text("{}", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "differs"):
                geometry_metadata(directory, provenance)

    def test_export_checks_actual_training_input_not_only_metadata(self):
        geometry = geometry_document(PCB_GEOMETRY)
        scene = make_scene("train", 1, geometry=geometry)
        document = scene_input(scene, "audio.f32")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "manifest.jsonl").write_text(json.dumps({"split": "train", "input_path": "input.json"}) + "\n", encoding="utf-8")
            path = root / "input.json"
            path.write_text(json.dumps(document), encoding="utf-8")
            self.assertEqual(srp_settings_metadata(root, geometry_points(geometry))["training_srp_settings_validated_inputs"], 1)
            document["geometry"]["microphones"][0]["x"] += .001
            path.write_text(json.dumps(document), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "geometry differs"):
                srp_settings_metadata(root, geometry_points(geometry_document(PCB_GEOMETRY)))

    def test_audit_rejects_pcm_truth_geometry_change_even_if_summary_hash_is_unchanged(self):
        geometry = geometry_document(PCB_GEOMETRY)
        digest = hashlib.sha256(PCB_GEOMETRY.read_bytes()).hexdigest()
        scene = make_scene("train", 1, geometry=geometry, geometry_source_sha256=digest)
        scene["geometryHash"] = canonical_hash(geometry)
        processing_input = copy.deepcopy(scene_input(scene, "audio.f32"))
        scene["geometry"]["microphones"][0]["x"] += .000001
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            executable = root / "srp.exe"
            executable.write_bytes(b"audit fixture only, never executed")
            (root / "geometry.json").write_bytes(PCB_GEOMETRY.read_bytes())
            metadata = {"status": "complete", "geometry_source_file": "geometry.json",
                        "geometry_source_sha256": digest, "geometryHash": canonical_hash(geometry_document(PCB_GEOMETRY)),
                        "srp_executable": str(executable), "srp_executable_sha256": hashlib.sha256(executable.read_bytes()).hexdigest(),
                        "counts": {"train": 1, "val": 0, "test": 0}, "completed": 1}
            row = {"sample_id": scene["scene_id"], "split": "train", "truth_path": "truth.json", "input_path": "input.json"}
            for name, document in (("dataset.json", metadata), ("truth.json", scene), ("input.json", processing_input)):
                (root / name).write_text(json.dumps(document), encoding="utf-8")
            (root / "manifest.jsonl").write_text(json.dumps(row) + "\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "PCM/steering geometry"):
                audit(root, 0)

    def test_stress_scenes_preserve_pcb_geometry_including_sector_masks(self):
        geometry = geometry_document(PCB_GEOMETRY)
        spec = next(item for item in make_plan(1) if item["family"] == "mask" and item["value"] == "sector16")
        scene = make_challenge(spec, 12820261023, geometry)
        self.assertEqual(scene_input(scene, "audio.f32")["geometry"], geometry)
        self.assertEqual(len(scene["disabled_channels"]), 16)
        np.testing.assert_array_equal(synthesize_audio(scene), synthesize_audio(scene, geometry_points(geometry)))

    def test_visual_augmentation_is_reproducible_and_never_for_validation(self):
        rgb = np.full((192, 320, 3), 120, dtype=np.uint8)
        first = augment_training_rgb(rgb, np.random.default_rng(7))
        second = augment_training_rgb(rgb, np.random.default_rng(7))
        np.testing.assert_array_equal(first, second)
        np.testing.assert_array_equal(rgb, np.full_like(rgb, 120))
        self.assertEqual(first.shape, rgb.shape)
        for split in ("val", "test"):
            with self.assertRaisesRegex(ValueError, "cannot modify"):
                FusionDataset("unused", split, augment=True)


if __name__ == "__main__":
    unittest.main()
