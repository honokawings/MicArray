"""Validate explicit camera hardware facts; never generate wiring or bitstreams.

report-only accepts well-formed unknown values (null) and lists missing evidence.
build-ready requires complete documented fields, but is not electrical signoff.
The mixed 339/357 reference image is not accepted as selected-SKU evidence.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
from typing import Any


FORMAT = "micarray-av-camera-hardware-v1"
LIBRARY_REFERENCE = "libfile_fde3_f-dbb0015cc61c8191b5bf59e7c9fe489e_c034c3aeaaa08191a048ba40c3b2aa9e"


def load_profile(path: Path) -> dict:
    def reject_constant(value: str) -> None:
        raise ValueError(f"Non-finite JSON constant is forbidden: {value}")

    def unique_keys(pairs: list[tuple[str, Any]]) -> dict:
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result

    data = json.loads(path.read_text(encoding="utf-8-sig"),
                      parse_constant=reject_constant, object_pairs_hook=unique_keys)
    if not isinstance(data, dict):
        raise ValueError("Profile root must be an object")
    return data


def validate_profile(profile: Any, mode: str = "report-only") -> dict:
    if mode not in ("report-only", "build-ready"):
        raise ValueError("mode must be report-only or build-ready")
    errors: list[str] = []
    missing: list[str] = []
    references: list[tuple[str, str]] = []

    def obj(value: Any, keys: set[str], path: str) -> dict:
        if not isinstance(value, dict):
            errors.append(f"{path}: expected object")
            return {}
        for key in sorted(keys - value.keys()):
            errors.append(f"{path}.{key}: missing schema key; use null for unknown")
        for key in sorted(value.keys() - keys, key=str):
            errors.append(f"{path}.{key}: unknown key")
        return value

    def field(value: Any, path: str, kind: str = "string", *,
              choices: tuple | None = None, low: float | None = None,
              high: float | None = None, require_true: bool = False) -> bool:
        if value is None:
            missing.append(path)
            return False
        finite_number = False
        if type(value) in (int, float):
            try:
                finite_number = math.isfinite(value)
            except OverflowError:
                pass
        valid = ((kind == "string" and isinstance(value, str) and bool(value.strip()))
                 or (kind == "bool" and type(value) is bool)
                 or (kind == "int" and type(value) is int)
                 or (kind == "number" and finite_number))
        if not valid:
            errors.append(f"{path}: expected finite {kind}, not {type(value).__name__}")
            return False
        if choices is not None and value not in choices:
            errors.append(f"{path}: unsupported value {value!r}")
            return False
        if low is not None and value < low or high is not None and value > high:
            errors.append(f"{path}: value outside permitted range")
            return False
        if require_true and value is not True:
            missing.append(f"{path}: confirmation must be true")
        return True

    def source(value: Any, path: str) -> None:
        if field(value, path):
            references.append((path, value))

    def nonfinite(value: Any, path: str) -> None:
        if isinstance(value, float) and not math.isfinite(value):
            errors.append(f"{path}: NaN/Infinity is forbidden")
        elif isinstance(value, dict):
            for key, child in value.items():
                nonfinite(child, f"{path}.{key}")
        elif isinstance(value, list):
            for index, child in enumerate(value):
                nonfinite(child, f"{path}[{index}]")

    nonfinite(profile, "profile")
    root = obj(profile, {"format", "selected_hardware", "source_documents", "connector", "power_rails",
                         "power_sequence", "io", "clock", "control", "sensor_mode", "pin_mapping",
                         "sensor_register_initialization", "review"}, "profile")
    field(root.get("format"), "format", choices=(FORMAT,))
    selected = obj(root.get("selected_hardware"), {"board", "sensor", "connection", "product_url", "selected_sku_id",
                   "module_revision", "lens_fov_claim_deg", "lens_distortion_claim", "lens_claim_is_calibration"}, "selected_hardware")
    for key, choices in (("board", ("Mini200K",)), ("sensor", ("OV5640",)),
                         ("connection", ("fpc24_header_dupont_fpga",))):
        field(selected.get(key), f"selected_hardware.{key}", choices=choices)
    for key in ("product_url", "selected_sku_id", "module_revision", "lens_distortion_claim"):
        field(selected.get(key), f"selected_hardware.{key}")
    field(selected.get("lens_fov_claim_deg"), "selected_hardware.lens_fov_claim_deg", "number", low=1, high=180)
    field(selected.get("lens_claim_is_calibration"), "selected_hardware.lens_claim_is_calibration", "bool", choices=(False,))

    documents: dict[str, dict] = {}
    source_list = root.get("source_documents")
    if not isinstance(source_list, list):
        errors.append("source_documents: expected array")
    else:
        for index, item in enumerate(source_list):
            path = f"source_documents[{index}]"
            item = obj(item, {"id", "scope", "applicability_confirmed"}, path)
            identifier = item.get("id")
            id_valid = field(identifier, path + ".id")
            field(item.get("scope"), path + ".scope", choices=("mixed_variant_reference", "product_listing", "selected_module", "adapter", "board", "mode", "review"))
            field(item.get("applicability_confirmed"), path + ".applicability_confirmed", "bool")
            if id_valid:
                if identifier in documents:
                    errors.append(f"{path}.id: duplicate source document ID")
                documents[identifier] = item
                if identifier == LIBRARY_REFERENCE and (item.get("scope") != "mixed_variant_reference"
                                                        or item.get("applicability_confirmed") is not False):
                    errors.append(f"{path}: known mixed-variant image cannot become selected-SKU evidence")

    connector_keys = {"pin_count", "pitch_mm", "contact_side", "pin1_orientation", "adapter_part_number", "adapter_product_reference",
                      "adapter_has_regulators", "adapter_has_level_shifters", "adapter_has_oscillator", "adapter_has_sccb_pullups",
                      "module_pinout_source_id", "adapter_source_id"}
    connector = obj(root.get("connector"), connector_keys, "connector")
    field(connector.get("pin_count"), "connector.pin_count", "int", choices=(24,))
    field(connector.get("pitch_mm"), "connector.pitch_mm", "number", low=0.001)
    field(connector.get("contact_side"), "connector.contact_side", choices=("top", "bottom", "double"))
    for key in ("pin1_orientation", "adapter_part_number", "adapter_product_reference"):
        field(connector.get(key), "connector." + key)
    for key in ("adapter_has_regulators", "adapter_has_level_shifters", "adapter_has_oscillator", "adapter_has_sccb_pullups"):
        field(connector.get(key), "connector." + key, "bool")
    for key in ("module_pinout_source_id", "adapter_source_id"):
        source(connector.get(key), "connector." + key)

    rails = obj(root.get("power_rails"), {"AVDD", "DVDD", "DOVDD", "AFVDD"}, "power_rails")
    for rail in ("AVDD", "DVDD", "DOVDD", "AFVDD"):
        path = "power_rails." + rail
        value = obj(rails.get(rail), {"required", "required_voltage_v", "measured_voltage_v", "source_id"}, path)
        field(value.get("required"), path + ".required", "bool")
        for key in ("required_voltage_v", "measured_voltage_v"):
            if value.get("required") is False:
                if value.get(key) is not None:
                    errors.append(path + "." + key + ": unused rail must remain null")
            else:
                field(value.get(key), path + "." + key, "number", low=0.000001)
        source(value.get("source_id"), path + ".source_id")
    sequence = obj(root.get("power_sequence"), {"confirmed", "source_id"}, "power_sequence")
    field(sequence.get("confirmed"), "power_sequence.confirmed", "bool", require_true=True)
    source(sequence.get("source_id"), "power_sequence.source_id")

    io = obj(root.get("io"), {"logic_voltage_v", "fpga_bank", "fpga_vccio_measured_v", "compatibility_confirmed", "source_id"}, "io")
    for key in ("logic_voltage_v", "fpga_vccio_measured_v"):
        field(io.get(key), "io." + key, "number", low=0.000001)
    field(io.get("fpga_bank"), "io.fpga_bank")
    field(io.get("compatibility_confirmed"), "io.compatibility_confirmed", "bool", require_true=True)
    source(io.get("source_id"), "io.source_id")
    clock = obj(root.get("clock"), {"xclk_hz", "pclk_max_hz", "source_id"}, "clock")
    for key in ("xclk_hz", "pclk_max_hz"):
        field(clock.get(key), "clock." + key, "int", low=1)
    source(clock.get("source_id"), "clock.source_id")
    control = obj(root.get("control"), {"sccb_address_7bit", "sccb_pullup_voltage_v", "reset_active_level", "pwdn_active_level", "sccb_confirmed", "source_id"}, "control")
    field(control.get("sccb_address_7bit"), "control.sccb_address_7bit", "int", low=0, high=127)
    field(control.get("sccb_pullup_voltage_v"), "control.sccb_pullup_voltage_v", "number", low=0.000001)
    for key in ("reset_active_level", "pwdn_active_level"):
        field(control.get(key), "control." + key, "int", choices=(0, 1))
    field(control.get("sccb_confirmed"), "control.sccb_confirmed", "bool", require_true=True)
    source(control.get("source_id"), "control.source_id")

    mode_keys = {"width", "height", "frames_per_second", "pixel_format", "vsync_active_level", "href_active_level", "pclk_sample_edge",
                 "rgb565_byte_order", "mode_confirmed", "timing_confirmed", "source_id"}
    sensor_mode = obj(root.get("sensor_mode"), mode_keys, "sensor_mode")
    for key in ("width", "height"):
        field(sensor_mode.get(key), "sensor_mode." + key, "int", low=1, high=4096)
    field(sensor_mode.get("frames_per_second"), "sensor_mode.frames_per_second", "number", low=0.000001)
    field(sensor_mode.get("pixel_format"), "sensor_mode.pixel_format", choices=("RGB565",))
    field(sensor_mode.get("rgb565_byte_order"), "sensor_mode.rgb565_byte_order", choices=("msb_first",))
    field(sensor_mode.get("pclk_sample_edge"), "sensor_mode.pclk_sample_edge", choices=("rising", "falling"))
    for key in ("vsync_active_level", "href_active_level"):
        field(sensor_mode.get(key), "sensor_mode." + key, "int", choices=(0, 1))
    for key in ("mode_confirmed", "timing_confirmed"):
        field(sensor_mode.get(key), "sensor_mode." + key, "bool", require_true=True)
    source(sensor_mode.get("source_id"), "sensor_mode.source_id")

    pins = root.get("pin_mapping")
    if pins is None:
        missing.append("pin_mapping")
    elif not isinstance(pins, list) or len(pins) != 24:
        errors.append("pin_mapping: expected 24 explicit entries or null")
    else:
        seen_sensor, seen_header, seen_pad = set(), set(), set()
        for index, entry in enumerate(pins):
            path = f"pin_mapping[{index}]"
            entry = obj(entry, {"sensor_pin", "signal", "role", "adapter_header_pin", "fpga_pad", "source_id"}, path)
            pin = entry.get("sensor_pin")
            if field(pin, path + ".sensor_pin", "int", low=1, high=24):
                if pin in seen_sensor:
                    errors.append(path + ".sensor_pin: duplicate physical pin")
                seen_sensor.add(pin)
            field(entry.get("signal"), path + ".signal")
            role = entry.get("role")
            field(role, path + ".role", choices=("signal", "power", "ground", "unused"))
            for key, seen in (("adapter_header_pin", seen_header), ("fpga_pad", seen_pad)):
                value = entry.get(key)
                # An explicitly unused pin has no connection; power/ground do
                # not name FPGA signal pads. No aliases or shorts are inferred.
                may_be_null = role == "unused" or (key == "fpga_pad" and role in ("power", "ground"))
                if value is None and may_be_null:
                    continue
                if field(value, path + "." + key):
                    normalized = value.strip().casefold()
                    if normalized in seen:
                        errors.append(path + "." + key + ": duplicate physical pin")
                    seen.add(normalized)
            source(entry.get("source_id"), path + ".source_id")

    initialization = obj(root.get("sensor_register_initialization"), {"status", "source_id"}, "sensor_register_initialization")
    field(initialization.get("status"), "sensor_register_initialization.status", choices=("pending", "documented"))
    if initialization.get("status") != "documented":
        missing.append("sensor_register_initialization.status: documented mode initialization required")
    source(initialization.get("source_id"), "sensor_register_initialization.source_id")
    review = obj(root.get("review"), {"electrical_confirmed", "pin_mapping_confirmed", "timing_confirmed", "source_id"}, "review")
    for key in ("electrical_confirmed", "pin_mapping_confirmed", "timing_confirmed"):
        field(review.get(key), "review." + key, "bool", require_true=True)
    source(review.get("source_id"), "review.source_id")

    for path, identifier in references:
        document = documents.get(identifier)
        if document is None:
            errors.append(f"{path}: unknown source document ID")
        elif document.get("scope") in ("mixed_variant_reference", "product_listing") or document.get("applicability_confirmed") is not True:
            missing.append(f"{path}: document applicability to this hardware is unconfirmed")

    errors = sorted(set(errors)); missing = sorted(set(missing))
    ready = not errors and not missing
    return {"format": "micarray-av-camera-validation-v1", "mode": mode,
            "status": "invalid" if errors else "fields_complete" if ready else "pending",
            "schema_valid": not errors, "build_ready": ready,
            "accepted": not errors and (mode == "report-only" or ready),
            "errors": errors, "missing": missing,
            "scope": "configuration-field completeness only; declared sources are not electrical signoff",
            "hardware_acceptance": False, "safe_to_program": False,
            "wiring_or_bitstream_generated": False, "sensor_registers_generated": False}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("--mode", choices=("report-only", "build-ready"), default="report-only")
    parser.add_argument("--report", type=Path, help="Optional new JSON evidence file; refuses overwrite")
    args = parser.parse_args(argv)
    try:
        profile = load_profile(args.profile)
        result = validate_profile(profile, args.mode)
        result["profile_sha256"] = hashlib.sha256(args.profile.read_bytes()).hexdigest()
        output = json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False) + "\n"
        if args.report:
            with args.report.open("x", encoding="utf-8") as report:
                report.write(output)
        print(output, end="")
    except (OSError, ValueError) as error:
        print(json.dumps({"status": "invalid", "accepted": False, "error": str(error)}, ensure_ascii=False))
        return 2
    return 0 if result["accepted"] else 2 if result["errors"] else 3


if __name__ == "__main__":
    raise SystemExit(main())
