"""Hardware contract tests use invented fixtures, never recommended voltages/pins."""
from __future__ import annotations

from contextlib import redirect_stdout
import copy
import io
import json
from pathlib import Path
import tempfile
import unittest

import camera_hardware_profile as hardware


PROJECT = Path(__file__).resolve().parents[3]
PENDING = PROJECT / "config/camera_pending.json"


def complete_synthetic_profile() -> dict:
    """Complete schema fixture; values and pins are intentionally not real hardware."""
    profile = hardware.load_profile(PENDING)
    profile["source_documents"].append({"id": "test-only-document", "scope": "review", "applicability_confirmed": True})
    profile["selected_hardware"].update(selected_sku_id="test-only-sku", module_revision="test-only-revision")
    profile["connector"].update(pin_count=24, pitch_mm=0.123, contact_side="top", pin1_orientation="test-only direction",
        adapter_part_number="test-only-adapter", adapter_product_reference="test-only-reference", adapter_has_regulators=False,
        adapter_has_level_shifters=False, adapter_has_oscillator=False, adapter_has_sccb_pullups=True,
        module_pinout_source_id="test-only-document", adapter_source_id="test-only-document")
    for rail in profile["power_rails"].values():
        rail.update(required=True, required_voltage_v=1.0, measured_voltage_v=1.0, source_id="test-only-document")
    profile["power_sequence"].update(confirmed=True, source_id="test-only-document")
    profile["io"].update(logic_voltage_v=1.0, fpga_bank="TEST_BANK", fpga_vccio_measured_v=1.0,
        compatibility_confirmed=True, source_id="test-only-document")
    profile["clock"].update(xclk_hz=1, pclk_max_hz=2, source_id="test-only-document")
    profile["control"].update(sccb_address_7bit=1, sccb_pullup_voltage_v=1.0, reset_active_level=0,
        pwdn_active_level=1, sccb_confirmed=True, source_id="test-only-document")
    profile["sensor_mode"].update(width=2, height=1, frames_per_second=1.0, pixel_format="RGB565", vsync_active_level=1,
        href_active_level=1, pclk_sample_edge="rising", rgb565_byte_order="msb_first", mode_confirmed=True,
        timing_confirmed=True, source_id="test-only-document")
    profile["pin_mapping"] = [{"sensor_pin": index, "signal": f"TEST_SIGNAL_{index}", "role": "signal",
        "adapter_header_pin": f"TEST_HEADER_{index}", "fpga_pad": f"TEST_PAD_{index}", "source_id": "test-only-document"}
        for index in range(1, 25)]
    profile["sensor_register_initialization"].update(status="documented", source_id="test-only-document")
    profile["review"].update(electrical_confirmed=True, pin_mapping_confirmed=True, timing_confirmed=True, source_id="test-only-document")
    return profile


class HardwareProfileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not PENDING.is_file():
            raise unittest.SkipTest("Requires config/camera_pending.json in the enclosing MicArray_AV workspace")

    def setUp(self):
        self.profile = hardware.load_profile(PENDING)
        (PROJECT / "_tmp").mkdir(exist_ok=True)

    def test_pending_preserves_selection_and_unknowns(self):
        self.assertEqual(self.profile["selected_hardware"]["board"], "Mini200K")
        self.assertEqual(self.profile["selected_hardware"]["lens_fov_claim_deg"], 120)
        self.assertIsNone(self.profile["pin_mapping"])
        self.assertIsNone(self.profile["connector"]["adapter_product_reference"])
        for rail in self.profile["power_rails"].values():
            self.assertIsNone(rail["required_voltage_v"])
            self.assertIsNone(rail["measured_voltage_v"])

    def test_report_only_lists_missing_without_claiming_ready(self):
        result = hardware.validate_profile(self.profile)
        self.assertTrue(result["accepted"])
        self.assertTrue(result["schema_valid"])
        self.assertEqual(result["status"], "pending")
        self.assertFalse(result["build_ready"])
        self.assertIn("pin_mapping", result["missing"])
        self.assertIn("clock.xclk_hz", result["missing"])
        self.assertFalse(result["wiring_or_bitstream_generated"])

    def test_build_ready_refuses_unknowns(self):
        result = hardware.validate_profile(self.profile, "build-ready")
        self.assertFalse(result["accepted"])
        self.assertGreater(len(result["missing"]), 40)

    def test_complete_fixture_is_not_permission_to_program(self):
        result = hardware.validate_profile(complete_synthetic_profile(), "build-ready")
        self.assertEqual(result["errors"], [])
        self.assertEqual(result["missing"], [])
        self.assertTrue(result["build_ready"])
        self.assertFalse(result["safe_to_program"])
        self.assertFalse(result["hardware_acceptance"])
        self.assertFalse(result["sensor_registers_generated"])

    def test_strict_numeric_and_boolean_types(self):
        for value in (True, "1.8", [], {}, float("nan"), float("inf"), -1, 0, 10 ** 1000):
            with self.subTest(value_type=type(value).__name__):
                profile = copy.deepcopy(self.profile)
                profile["io"]["logic_voltage_v"] = value
                self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        for value in (1, "true", [], {}):
            profile = copy.deepcopy(self.profile)
            profile["review"]["electrical_confirmed"] = value
            self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_false_confirmation_blocks_build(self):
        profile = complete_synthetic_profile()
        profile["review"]["electrical_confirmed"] = False
        result = hardware.validate_profile(profile, "build-ready")
        self.assertTrue(result["schema_valid"])
        self.assertFalse(result["build_ready"])

    def test_known_reference_cannot_be_promoted_to_exact_sku(self):
        self.profile["source_documents"][0].update(scope="selected_module", applicability_confirmed=True)
        self.assertFalse(hardware.validate_profile(self.profile)["schema_valid"])

    def test_mixed_reference_is_not_valid_pinout_evidence(self):
        profile = complete_synthetic_profile()
        profile["connector"]["module_pinout_source_id"] = hardware.LIBRARY_REFERENCE
        result = hardware.validate_profile(profile, "build-ready")
        self.assertTrue(result["schema_valid"])
        self.assertFalse(result["build_ready"])

    def test_missing_or_duplicate_source_document_rejected(self):
        profile = complete_synthetic_profile()
        profile["clock"]["source_id"] = "not-declared"
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        profile = complete_synthetic_profile()
        profile["source_documents"].append(copy.deepcopy(profile["source_documents"][0]))
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_duplicate_physical_pins_rejected(self):
        for key in ("sensor_pin", "adapter_header_pin", "fpga_pad"):
            with self.subTest(key=key):
                profile = complete_synthetic_profile()
                profile["pin_mapping"][1][key] = profile["pin_mapping"][0][key]
                self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        profile = complete_synthetic_profile()
        profile["pin_mapping"][1]["fpga_pad"] = " test_pad_1 "
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_pin_count_and_index_must_be_exact(self):
        for value in (0, 25, True, "1"):
            profile = complete_synthetic_profile()
            profile["pin_mapping"][0]["sensor_pin"] = value
            self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        profile = complete_synthetic_profile()
        profile["pin_mapping"].pop()
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_unused_pins_and_rails_need_explicit_documented_state(self):
        profile = complete_synthetic_profile()
        profile["power_rails"]["AFVDD"].update(required=False, required_voltage_v=None, measured_voltage_v=None)
        profile["pin_mapping"][23].update(role="unused", adapter_header_pin=None, fpga_pad=None)
        self.assertTrue(hardware.validate_profile(profile, "build-ready")["build_ready"])
        profile["power_rails"]["AFVDD"]["measured_voltage_v"] = 1.0
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_sensor_initialization_remains_a_separate_gate(self):
        profile = complete_synthetic_profile()
        profile["sensor_register_initialization"]["status"] = "pending"
        self.assertFalse(hardware.validate_profile(profile, "build-ready")["build_ready"])
        profile["sensor_register_initialization"]["registers"] = [0, 1]
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])

    def test_missing_schema_keys_unknown_keys_and_wrong_containers_rejected(self):
        for section in ("io", "clock", "connector", "sensor_mode"):
            profile = copy.deepcopy(self.profile)
            profile[section] = []
            self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        profile = copy.deepcopy(self.profile)
        del profile["io"]["logic_voltage_v"]
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        profile = copy.deepcopy(self.profile)
        profile["io"]["suggested_voltage"] = 1
        self.assertFalse(hardware.validate_profile(profile)["schema_valid"])
        self.assertFalse(hardware.validate_profile([])["schema_valid"])

    def test_json_duplicate_keys_and_nonfinite_tokens_are_rejected(self):
        with tempfile.TemporaryDirectory(dir=PROJECT / "_tmp") as directory:
            path = Path(directory) / "bad.json"
            for text in ('{"io":1,"io":2}', '{"value":NaN}', '{"value":Infinity}', '[]'):
                path.write_text(text, encoding="utf-8")
                with self.assertRaises(ValueError):
                    hardware.load_profile(path)

    def test_cli_exit_codes_and_no_report_overwrite(self):
        with tempfile.TemporaryDirectory(dir=PROJECT / "_tmp") as directory:
            report = Path(directory) / "report.json"
            with redirect_stdout(io.StringIO()):
                self.assertEqual(hardware.main([str(PENDING), "--report", str(report)]), 0)
            before = report.read_bytes()
            with redirect_stdout(io.StringIO()):
                self.assertEqual(hardware.main([str(PENDING), "--mode", "build-ready"]), 3)
                self.assertEqual(hardware.main([str(PENDING), "--report", str(report)]), 2)
            self.assertEqual(report.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
