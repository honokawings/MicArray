"""Geometry provenance/routing regressions; no hardware is accessed."""
import contextlib
import copy
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest

import m128_tool
import mini200k_geometry as geometry


EVIDENCE = Path(__file__).resolve().parents[3] / "evidence/hardware"


class GeometryImportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not EVIDENCE.is_dir():
            raise unittest.SkipTest("Requires evidence/hardware in the enclosing MicArray_AV workspace")
        cls.document = json.loads((EVIDENCE / "geometry_canonical.json").read_text(encoding="utf-8-sig"))
        cls.channel_csv = (EVIDENCE / "channel_map.csv").read_text(encoding="utf-8-sig")

    def test_wire_permutation_matches_all_documented_csv_rows(self):
        canonical = geometry.validate_geometry(self.document)
        mapping = geometry.validate_channel_map(self.channel_csv, canonical)
        self.assertEqual(sorted(mapping), list(range(128)))
        self.assertEqual(mapping, [geometry.raw_to_canonical(i) for i in range(128)])
        self.assertEqual([mapping[i] for i in (0, 1, 63, 64, 95, 96, 127)],
                         [1, 0, 62, 97, 126, 65, 94])

    def test_wire_output_moves_coordinates_and_designator_together(self):
        result = geometry.convert(EVIDENCE / "geometry_canonical.json", EVIDENCE / "channel_map.csv", "wire-v1")
        for channel, point in enumerate(result["microphones"]):
            original = self.document["microphones"][geometry.raw_to_canonical(channel)]
            self.assertEqual(point, {**original, "channel": channel})
        self.assertFalse(result["metadata"]["current_hardware_mapping_confirmed"])
        self.assertFalse(result["metadata"]["current_firmware_layout_detected"])

    def test_canonical_layout_keeps_channel_identity(self):
        result = geometry.convert(EVIDENCE / "geometry_canonical.json", EVIDENCE / "channel_map.csv", "canonical")
        self.assertEqual(result["microphones"], self.document["microphones"])
        self.assertEqual(result["metadata"]["output_channel_to_canonical"], list(range(128)))

    def test_reject_missing_duplicate_invalid_and_nonfinite_geometry(self):
        mutations = [lambda d: d["microphones"].pop(),
                     lambda d: d["microphones"][0].pop("x"),
                     lambda d: d["microphones"][0].update(channel=1),
                     lambda d: d["microphones"][0].update(channel=True),
                     lambda d: d["microphones"][0].update(channel=0.0),
                     lambda d: d["microphones"][0].update(x=float("nan")),
                     lambda d: d["microphones"][0].update(x=float("inf")),
                     lambda d: d["microphones"][0].update(x=10 ** 400),
                     lambda d: d["microphones"][0].update(x=True),
                     lambda d: d["microphones"][0].update(x=2.01),
                     lambda d: d["microphones"][0].update(designator="U2"),
                     lambda d: d.update(units="mm")]
        for index, mutate in enumerate(mutations):
            with self.subTest(index=index):
                document = copy.deepcopy(self.document)
                mutate(document)
                with self.assertRaises(ValueError):
                    geometry.validate_geometry(document)

    def test_reject_duplicate_positions_and_collinear_geometry(self):
        document = copy.deepcopy(self.document)
        for axis in "xyz":
            document["microphones"][0][axis] = document["microphones"][1][axis]
        with self.assertRaises(ValueError):
            geometry.validate_geometry(document)
        for point in document["microphones"]:
            point.update(x=point["channel"] * .001, y=0, z=0)
        with self.assertRaises(ValueError):
            geometry.validate_geometry(document)

    def test_reject_invalid_channel_csv(self):
        lines = self.channel_csv.splitlines()
        invalids = ["\n".join(lines[:-1]), "\n".join(lines[:-1] + [lines[1]]),
                    self.channel_csv.replace("0,H1,6,CLK0,7,U1,0,VCC", "0,H1,6,CLK0,7,U1,0,GND", 1),
                    self.channel_csv.replace("-0.02077", "nan", 1),
                    self.channel_csv.replace("geometry_channel", "missing_channel", 1)]
        canonical = geometry.validate_geometry(self.document)
        for index, text in enumerate(invalids):
            with self.subTest(index=index), self.assertRaises(ValueError):
                geometry.validate_channel_map(text, canonical)

    def test_reject_implicit_or_unknown_layout(self):
        for layout in (None, "auto", ""):
            with self.subTest(layout=layout), self.assertRaises(ValueError):
                geometry.convert(EVIDENCE / "geometry_canonical.json", EVIDENCE / "channel_map.csv", layout)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            geometry.main(["--geometry", "a", "--channel-map", "b", "--output", "c"])

    def test_duplicate_json_keys_are_rejected(self):
        with self.assertRaises(ValueError):
            json.loads('{"channel": 0, "channel": 1}', object_pairs_hook=geometry._object)

    def test_cli_writes_new_file_preserves_sources_and_refuses_overwrite(self):
        # Keep every temporary file on D/E, including when Python TEMP points to C.
        with tempfile.TemporaryDirectory(dir=EVIDENCE, prefix="geometry_test_") as temp:
            output = Path(temp) / "geometry.json"
            args = ["--geometry", str(EVIDENCE / "geometry_canonical.json"),
                    "--channel-map", str(EVIDENCE / "channel_map.csv"),
                    "--layout", "wire-v1", "--output", str(output)]
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(geometry.main(args), 0)
            data = output.read_bytes()
            result = json.loads(data)
            for source in result["metadata"]["source_files"]:
                self.assertEqual(source["sha256"], hashlib.sha256(Path(source["path"]).read_bytes()).hexdigest())
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                geometry.main(args)
            self.assertEqual(output.read_bytes(), data)

    def test_copied_rtl_fixture_is_decoded_in_wire_order(self):
        raw = (EVIDENCE / "selftest_packet_v1.bin").read_bytes()
        self.assertEqual(hashlib.sha256(raw).hexdigest(),
                         "0ee3bf2bd10ae3fc20716fc977197b85b958497e5889b638ec4299566ab5fcdb")
        packet = m128_tool.decode(raw)
        self.assertEqual((packet["sequence"], packet["epoch"], packet["flags"]), (0, 1, 16))
        self.assertEqual([frame[0] for frame in packet["frames"]], [96, 97, 98])
        pcm = packet["frames"][0][1]
        samples = [int.from_bytes(pcm[c * 3:c * 3 + 3], "little", signed=True) for c in range(128)]
        self.assertEqual(samples[:4], [-3248570, -5381647, -5010411, -2633031])
        result = geometry.convert(EVIDENCE / "geometry_canonical.json", EVIDENCE / "channel_map.csv", "wire-v1")
        self.assertEqual(result["microphones"][0]["designator"], "U2")
        self.assertEqual(result["microphones"][1]["designator"], "U1")

    def test_copied_evidence_matches_manifest(self):
        manifest = json.loads((EVIDENCE / "manifest.json").read_text(encoding="utf-8-sig"))
        self.assertFalse(manifest["hardware_accessed"])
        for entry in manifest["files"]:
            data = (EVIDENCE / entry["snapshot"]).read_bytes()
            self.assertEqual(len(data), entry["bytes"])
            self.assertEqual(hashlib.sha256(data).hexdigest(), entry["sha256"])


if __name__ == "__main__":
    unittest.main()
