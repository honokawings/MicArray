"""Generate explicit ONNX interface test artifacts; never performance fixtures."""

import argparse
import json
import hashlib
import shutil
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper
from PIL import Image

from .data import FusionDataset
from ..simulation.scene_model import synthesize_audio


def make_pipeline_fixtures(dataset, destination):
    root, destination = Path(dataset), Path(destination)
    rows = [json.loads(line) for line in (root / "manifest.jsonl").read_text(encoding="utf-8").splitlines() if line]
    validation = [row for row in rows if row["split"] == "val"]
    chosen = [next(row for row in validation if row["active_count"] == 1),
              next(row for row in validation if row["active_count"] > 1)]
    destination.mkdir(parents=True, exist_ok=False)
    evidence = {"selection": "first validation single-source and first validation multi-source; no prediction/score filtering", "cases": []}
    for row in chosen:
        folder = destination / row["sample_id"]
        folder.mkdir()
        scene = json.loads((root / row["truth_path"]).read_text(encoding="utf-8"))
        pcm = synthesize_audio(scene).astype("<f4").tobytes(order="C")
        digest = hashlib.sha256(pcm).hexdigest()
        if digest != row["pcm_sha256"]:
            raise ValueError("Frozen validation PCM reconstruction mismatch")
        with (folder / "audio.f32").open("xb") as handle:
            handle.write(pcm)
        shutil.copy2(root / row["truth_path"], folder / "truth.json")
        shutil.copy2(root / row["rgb_path"], folder / "rgb.png")
        document = json.loads((root / row["input_path"]).read_text(encoding="utf-8"))
        document["pcm"]["path"] = "audio.f32"
        with (folder / "input.json").open("x", encoding="utf-8") as handle:
            json.dump(document, handle, indent=2, allow_nan=False)
        evidence["cases"].append({"scene_id": row["sample_id"], "active_count": row["active_count"],
                                  "pcm_sha256": digest, "rgb_sha256": row["rgb_sha256"]})
    with (destination / "fixture-evidence.json").open("x", encoding="utf-8") as handle:
        json.dump(evidence, handle, indent=2, allow_nan=False)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--export-dir", required=True)
    parser.add_argument("--dataset", required=True)
    parser.add_argument("--pipeline-output", help="new directory with first validation one/multi-source PCM/RGB cases")
    args = parser.parse_args()
    output = Path(args.export_dir)
    with np.load(output / "golden_input_output.npz", allow_pickle=False) as example:
        for key in ("input", "output"):
            values = np.asarray(example[key], dtype="<f4")
            destination = output / f"golden_{key}.f32"
            with destination.open("xb") as handle:
                handle.write(values.tobytes(order="C"))
    dataset = FusionDataset(args.dataset, "val")
    with np.load(dataset.files[0], allow_pickle=False) as sample:
        Image.fromarray(sample["rgb"]).save(output / "golden_rgb.png")
        heat = np.asarray(sample["heat"], dtype="<f4")
        with (output / "golden_heat.f32").open("xb") as handle:
            handle.write(heat.tobytes(order="C"))
        (output / "golden_heat.json").write_text(json.dumps({"rows": heat.shape[0], "columns": heat.shape[1],
                                                           "dtype": "float32_le", "layout": "row_major"}), encoding="utf-8")
    wrong = helper.make_tensor("bad", TensorProto.FLOAT, [1, 1260, 8], [0.0] * (1260 * 8))
    graph = helper.make_graph([helper.make_node("Constant", [], ["detections"], value=wrong)],
                              "explicit_shape_rejection_fixture",
                              [helper.make_tensor_value_info("rgb_srp", TensorProto.FLOAT, [1, 4, 192, 320])],
                              [helper.make_tensor_value_info("detections", TensorProto.FLOAT, [1, 1260, 8])])
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=9)
    onnx.checker.check_model(model)
    onnx.save(model, output / "shape-invalid.onnx")
    if args.pipeline_output:
        make_pipeline_fixtures(args.dataset, args.pipeline_output)
    print(str(output), flush=True)


if __name__ == "__main__":
    main()
