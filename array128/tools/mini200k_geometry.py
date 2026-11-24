"""Import documented Mini200K array coordinates for an explicit PCM layout.

This is a file-only conversion. It does not detect firmware, access the board,
or certify physical channel identity. Both inputs are required even for the
canonical layout so the documented routing is cross-checked, not guessed.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import math
from pathlib import Path
import re


CHANNELS = 128
LAYOUTS = ("wire-v1", "canonical")


def raw_to_canonical(raw: int) -> int:
    """Mirror array128_pcm_cdc_reorder.sv:31-37, without changing PCM."""
    if type(raw) is not int or not 0 <= raw < CHANNELS:
        raise ValueError("raw channel must be an integer in 0..127")
    swapped = raw ^ 1
    return swapped if raw < 64 else swapped + 32 if raw < 96 else swapped - 32


def _object(pairs: list[tuple[str, object]]) -> dict:
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key: {key}")
        result[key] = value
    return result


def _reject_constant(value: str) -> None:
    raise ValueError(f"non-finite JSON number: {value}")


def _number(value: object, name: str) -> float:
    if type(value) not in (int, float):
        raise ValueError(f"{name} must be a finite number")
    try:
        number = float(value)
    except (OverflowError, ValueError) as error:
        raise ValueError(f"{name} must be a finite number") from error
    if not math.isfinite(number):
        raise ValueError(f"{name} must be a finite number")
    if abs(number) > 2:
        raise ValueError(f"{name} must be within +/-2 metres")
    return number


def validate_geometry(document: object) -> list[dict]:
    """Match the upstream array128/src/geometry.cpp geometry constraints."""
    if not isinstance(document, dict):
        raise ValueError("geometry root must be an object")
    if document.get("format") != "micarray128-geometry-v1" or document.get("units") != "m":
        raise ValueError("expected micarray128-geometry-v1 in metres")
    points = document.get("microphones")
    if not isinstance(points, list) or len(points) != CHANNELS:
        raise ValueError("exactly 128 microphones are required")
    ordered = [None] * CHANNELS
    for point in points:
        if not isinstance(point, dict):
            raise ValueError("each microphone must be an object")
        channel = point.get("channel")
        if type(channel) is not int or not 0 <= channel < CHANNELS:
            raise ValueError("channel must be an integer in 0..127")
        if ordered[channel] is not None:
            raise ValueError(f"duplicate channel: {channel}")
        if point.get("designator") != f"U{channel + 1}":
            raise ValueError(f"canonical channel {channel} must identify U{channel + 1}")
        ordered[channel] = {"channel": channel, "designator": point["designator"],
                            **{axis: _number(point.get(axis), axis) for axis in "xyz"}}
    for index, a in enumerate(ordered):
        for b in ordered[:index]:
            if sum((a[k] - b[k]) ** 2 for k in "xyz") < 1e-10:
                raise ValueError("duplicate or too-close microphone positions")
    origin = ordered[0]
    maximum_area_squared = 0.0
    for index in range(1, CHANNELS):
        a = [ordered[index][axis] - origin[axis] for axis in "xyz"]
        for j in range(index + 1, CHANNELS):
            b = [ordered[j][axis] - origin[axis] for axis in "xyz"]
            cross = [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                     a[0] * b[1] - a[1] * b[0]]
            maximum_area_squared = max(maximum_area_squared, sum(v * v for v in cross))
    if maximum_area_squared < 1e-12:
        raise ValueError("collinear geometry cannot resolve two angular coordinates")
    return ordered


def _csv_index(value: object, upper: int, name: str) -> int:
    if not isinstance(value, str) or not re.fullmatch(r"0|[1-9][0-9]*", value):
        raise ValueError(f"{name} must be a decimal integer")
    result = int(value)
    if result >= upper:
        raise ValueError(f"{name} out of range")
    return result


def validate_channel_map(text: str, canonical: list[dict]) -> list[int]:
    reader = csv.DictReader(io.StringIO(text))
    required = {"data_lane", "geometry_channel", "select_level", "mic_designator",
                "x_m", "y_m", "z_m"}
    fields = reader.fieldnames or []
    if len(set(fields)) != len(fields) or not required.issubset(fields):
        raise ValueError("channel CSV has missing or duplicate columns")
    rows = list(reader)
    if len(rows) != CHANNELS:
        raise ValueError("channel CSV must have exactly 128 rows")
    mapping = [None] * CHANNELS
    seen = set()
    for row in rows:
        if None in row or any(value is None for value in row.values()):
            raise ValueError("malformed channel CSV row")
        lane = _csv_index(row["data_lane"], 64, "data_lane")
        channel = _csv_index(row["geometry_channel"], CHANNELS, "geometry_channel")
        select = row["select_level"]
        if select not in ("GND", "VCC"):
            raise ValueError("select_level must be GND or VCC")
        wire = lane * 2 + (select == "VCC")
        if mapping[wire] is not None or channel in seen:
            raise ValueError("duplicate lane/select pair or geometry channel")
        point = canonical[channel]
        if row["mic_designator"] != point["designator"]:
            raise ValueError("channel CSV designator does not match canonical geometry")
        for axis in "xyz":
            try:
                coordinate = float(row[f"{axis}_m"])
            except (TypeError, ValueError) as error:
                raise ValueError("invalid CSV coordinate") from error
            if not math.isfinite(coordinate) or abs(coordinate - point[axis]) > 1e-9:
                raise ValueError("channel CSV coordinate does not match canonical geometry")
        if channel != raw_to_canonical(wire):
            raise ValueError("channel CSV does not match the documented wire-v1 RTL permutation")
        mapping[wire] = channel
        seen.add(channel)
    if sorted(mapping) != list(range(CHANNELS)):
        raise ValueError("channel map is not a complete permutation")
    return mapping


def convert(geometry_path: Path, channel_map_path: Path, layout: str) -> dict:
    if layout not in LAYOUTS:
        raise ValueError("select wire-v1 or canonical explicitly")
    geometry_bytes = geometry_path.read_bytes()
    channel_bytes = channel_map_path.read_bytes()
    document = json.loads(geometry_bytes.decode("utf-8-sig"), object_pairs_hook=_object,
                          parse_constant=_reject_constant)
    canonical = validate_geometry(document)
    mapping = validate_channel_map(channel_bytes.decode("utf-8-sig"), canonical)
    selected = mapping if layout == "wire-v1" else list(range(CHANNELS))
    points = [{**canonical[source], "channel": output}
              for output, source in enumerate(selected)]
    sources = [{"path": str(path.resolve()), "sha256": hashlib.sha256(data).hexdigest()}
               for path, data in ((geometry_path, geometry_bytes), (channel_map_path, channel_bytes))]
    return {"format": "micarray128-geometry-v1", "units": "m",
            "name": f"Mini200K documented PCB1 geometry ({layout}; hardware unverified)",
            "microphones": points,
            "metadata": {
                "schema": "mini200k-geometry-import-v1", "selected_pcm_layout": layout,
                "source_files": sources, "source_geometry_metadata": document.get("metadata", {}),
                "source_metadata_scope": "Historical source claims; not current hardware acceptance",
                "output_channel_to_canonical": selected,
                "coordinate_transform": "none; original metres, origin and axes preserved",
                "wire_v1_rule": "s=raw^1; raw<64?s:raw<96?s+32:s-32",
                "mapping_evidence": "channel_map.csv checked against canonical geometry and documented RTL rule",
                "current_hardware_mapping_confirmed": False,
                "current_firmware_layout_detected": False,
                "acoustic_calibration_validated": False,
                "camera_calibration_validated": False}}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--geometry", type=Path, required=True)
    parser.add_argument("--channel-map", type=Path, required=True)
    parser.add_argument("--layout", choices=LAYOUTS, required=True,
                        help="layout of PCM columns entering the host; never inferred from magic")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        document = convert(args.geometry, args.channel_map, args.layout)
        payload = json.dumps(document, ensure_ascii=False, indent=2, allow_nan=False) + "\n"
        # Evidence names are append-only: no automatic overwrite or directory creation.
        with args.output.open("x", encoding="utf-8", newline="\n") as output:
            output.write(payload)
    except (OSError, ValueError, TypeError) as error:
        parser.exit(2, f"geometry import rejected: {error}\n")
    print(json.dumps({"output": str(args.output.resolve()), "layout": args.layout,
                      "channels": CHANNELS, "current_hardware_mapping_confirmed": False}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
