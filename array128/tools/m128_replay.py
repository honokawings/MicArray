"""Audit M128CAP1 recordings or replay one continuous segment over loopback.

This uses the production companion tool's M128 v1 decoder. Original UDP bytes
are preserved. Host arrival timestamps are pacing observations, not FPGA sample
timestamps or camera exposure times. Replay never sends to a hardware address.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
import ipaddress
import json
import math
from pathlib import Path
import socket
import struct
import sys
import tempfile
import time
from typing import BinaryIO, Callable, Iterator

from m128_tool import MASK64, decode, reference


MAGIC = b"M128CAP1"
RECORD_BYTES = 1224
METADATA = struct.Struct(">QQ")
ERROR_FLAGS = 0x2F


@dataclass(frozen=True)
class CaptureRecord:
    index: int
    arrival_ns: int
    run_id: int
    payload: bytes


def records(source: BinaryIO, hasher=None) -> Iterator[CaptureRecord]:
    """Read exact fixed-size records; malformed and truncated files fail closed."""
    magic = source.read(len(MAGIC))
    if hasher is not None:
        hasher.update(magic)
    if magic != MAGIC:
        raise ValueError("not a M128CAP1 capture (missing or invalid 8-byte magic)")
    index = 0
    while raw := source.read(RECORD_BYTES):
        if hasher is not None:
            hasher.update(raw)
        if len(raw) != RECORD_BYTES:
            raise ValueError(f"truncated record {index}: {len(raw)}/{RECORD_BYTES} bytes")
        arrival_ns, run_id = METADATA.unpack_from(raw)
        yield CaptureRecord(index, arrival_ns, run_id, raw[METADATA.size:])
        index += 1


def _mode(packet: dict) -> str:
    return "selftest" if packet["flags"] & 0x10 else "acquisition"


def _new_segment(record: CaptureRecord, packet: dict, reasons: list[str],
                 segment_id: int) -> dict:
    return {
        "id": segment_id,
        "start_record": record.index,
        "end_record": record.index,
        "records": 0,
        "run_id": str(record.run_id),
        "epoch": packet["epoch"],
        "mode": _mode(packet),
        "boundary_reasons": reasons,
        "first_arrival_ns": str(record.arrival_ns),
        "last_arrival_ns": str(record.arrival_ns),
        "first_sequence": str(packet["sequence"]),
        "last_sequence": str(packet["sequence"]),
        "first_frame_id": str(packet["frames"][0][0]),
        "last_frame_id": str(packet["frames"][-1][0]),
        "flags_or": 0,
        "error_flag_records": 0,
        "selftest_mismatching_frames": 0,
        "internal_frame_errors": 0,
        "replayable": True,
        # Even acquisition-mode PCM can be synthetic or from the wrong bitstream.
        "hardware_verified": False,
        "eligible_for_localization": False,
    }


def audit_capture(path: Path) -> dict:
    """Return deterministic structure/continuity evidence without opening sockets.

    Invalid packet records are reported and break continuity; the next valid
    record begins a new segment. A segment is a replay unit, not a claim of
    calibrated/healthy acoustic data. Overall validity rejects invalid records,
    truncated input, and within-packet frame discontinuities.
    """
    path = Path(path)
    result = {
        "format": "micarray128-capture-audit-v1",
        "capture_sha256": None,
        "capture_bytes": None,
        "status": "INVALID_CAPTURE",
        "records": 0,
        "valid_records": 0,
        "invalid_records": 0,
        "internal_frame_errors": 0,
        "sequence_boundary_count": 0,
        "frame_boundary_count": 0,
        "arrival_regressions": 0,
        "selftest_records": 0,
        "acquisition_records": 0,
        "selftest_mismatching_frames": 0,
        "error_flag_records": 0,
        "segments": [],
        "errors": [],
        "complete": True,
        "source_address": None,
        "firmware_identity": None,
        "channel_mapping": None,
        "hardware_verified": False,
        "scope": (
            "Recorded packets only. Also inspect recorder manifest, source filtering, "
            "host queue drops, actual firmware identity and channel mapping. "
            "Host arrivals are not sample/exposure timestamps. Selftest is never "
            "acoustic input. No geometry, calibration or AV alignment is certified."
        ),
    }
    previous = None
    segment = None
    pending_reason = "capture_start"
    ref = None
    hasher = hashlib.sha256()
    with path.open("rb") as source:
        try:
            for record in records(source, hasher):
                result["records"] += 1
                try:
                    packet = decode(record.payload)
                except ValueError as error:
                    result["invalid_records"] += 1
                    result["errors"].append({"record": record.index, "error": str(error)})
                    previous = None
                    segment = None
                    pending_reason = "after_invalid_record"
                    continue
                result["valid_records"] += 1
                mode = _mode(packet)
                result[mode + "_records"] += 1
                reasons = []
                if previous is None:
                    reasons.append(pending_reason)
                else:
                    old_record, old_packet = previous
                    if record.run_id != old_record.run_id:
                        reasons.append("run_changed")
                    if packet["epoch"] != old_packet["epoch"]:
                        reasons.append("epoch_changed")
                    if mode != _mode(old_packet):
                        reasons.append("mode_changed")
                    if record.arrival_ns < old_record.arrival_ns:
                        reasons.append("arrival_regressed")
                        result["arrival_regressions"] += 1
                    # Packet/frame continuity is scoped to a run, epoch and mode.
                    if not any(r in reasons for r in ("run_changed", "epoch_changed", "mode_changed")):
                        if packet["sequence"] != (old_packet["sequence"] + 1) & MASK64:
                            reasons.append("sequence_discontinuity")
                            result["sequence_boundary_count"] += 1
                        if packet["frames"][0][0] != (old_packet["frames"][-1][0] + 1) & MASK64:
                            reasons.append("frame_discontinuity")
                            result["frame_boundary_count"] += 1
                    if old_packet.get("internal_frame_errors"):
                        reasons.append("after_internal_frame_error")
                internal_errors = sum(
                    b[0] != (a[0] + 1) & MASK64
                    for a, b in zip(packet["frames"], packet["frames"][1:])
                )
                if internal_errors:
                    reasons.append("internal_frame_error")
                packet["internal_frame_errors"] = internal_errors
                if reasons:
                    segment = _new_segment(record, packet, reasons, len(result["segments"]))
                    result["segments"].append(segment)
                assert segment is not None
                segment["records"] += 1
                segment["end_record"] = record.index
                segment["last_arrival_ns"] = str(record.arrival_ns)
                segment["last_sequence"] = str(packet["sequence"])
                segment["last_frame_id"] = str(packet["frames"][-1][0])
                segment["flags_or"] |= packet["flags"]
                segment["internal_frame_errors"] += internal_errors
                result["internal_frame_errors"] += internal_errors
                if internal_errors:
                    segment["replayable"] = False
                if packet["flags"] & ERROR_FLAGS:
                    segment["error_flag_records"] += 1
                    result["error_flag_records"] += 1
                if mode == "selftest":
                    if ref is None:
                        ref = reference()
                    mismatches = sum(
                        pcm != ref[(frame_id % 16) * 384:(frame_id % 16 + 1) * 384]
                        for frame_id, pcm in packet["frames"]
                    )
                    segment["selftest_mismatching_frames"] += mismatches
                    result["selftest_mismatching_frames"] += mismatches
                previous = record, packet
        except ValueError as error:
            result["complete"] = False
            result["errors"].append({"record": result["records"], "error": str(error)})
        # A bad magic can stop parsing before EOF. Include the remainder in the
        # evidence digest too; for a valid file this loop reads nothing.
        while remainder := source.read(1024 * 1024):
            hasher.update(remainder)
        result["capture_bytes"] = source.tell()
    result["capture_sha256"] = hasher.hexdigest()
    if not result["records"]:
        result["errors"].append({"record": None, "error": "capture contains no complete records"})
    if (result["complete"] and result["valid_records"] and not result["invalid_records"]
            and not result["internal_frame_errors"]):
        result["status"] = "VALID_CAPTURE_WITH_BOUNDARIES" if len(result["segments"]) > 1 else "VALID_CAPTURE"
    return result


def loopback_address(value: str) -> str:
    try:
        address = ipaddress.IPv4Address(value)
    except ipaddress.AddressValueError as error:
        raise ValueError("destination must be an explicit IPv4 loopback address") from error
    if not address.is_loopback:
        raise ValueError("replay destination must be IPv4 loopback (127.0.0.0/8)")
    return str(address)


@contextmanager
def segment_snapshot(path: Path, segment: dict, expected_sha256: str):
    """Freeze selected bytes and bind them to the audit before opening a socket.

    Read the whole capture so its SHA covers even unselected records. The bounded
    memory buffer spills only into the independent project's directory, and is
    deleted on close. Subsequent source replacement cannot affect sent bytes.
    """
    temp_directory = Path(__file__).resolve().parents[3]
    with tempfile.SpooledTemporaryFile(max_size=8 * 1024 * 1024, mode="w+b",
                                      dir=temp_directory) as snapshot:
        snapshot.write(MAGIC)
        hasher = hashlib.sha256()
        count = 0
        with path.open("rb") as source:
            for record in records(source, hasher):
                if segment["start_record"] <= record.index <= segment["end_record"]:
                    snapshot.write(METADATA.pack(record.arrival_ns, record.run_id))
                    snapshot.write(record.payload)
                    count += 1
        if hasher.hexdigest() != expected_sha256 or count != segment["records"]:
            raise ValueError("capture changed during audit; nothing was sent")
        snapshot.seek(0)
        yield snapshot


def pace_records(items: Iterator[CaptureRecord], pacing: str, speed: float,
                 rate: float | None, send: Callable[[bytes], None],
                 clock: Callable[[], float] = time.perf_counter,
                 sleep: Callable[[float], None] = time.sleep) -> dict:
    """Pace a continuous selected segment using an injectable monotonic clock.

    Recorded arrival spacing preserves observed network bursts. Fixed-rate pacing
    is explicitly synthetic and does not change payload frame IDs or timestamps.
    """
    if pacing not in ("arrival", "rate"):
        raise ValueError("pacing must be arrival or rate")
    if not math.isfinite(speed) or speed <= 0:
        raise ValueError("speed must be finite and positive")
    if pacing == "rate" and (rate is None or not math.isfinite(rate) or rate <= 0):
        raise ValueError("rate pacing requires a finite positive --rate")
    if pacing == "arrival" and rate is not None:
        raise ValueError("--rate is valid only with --pacing rate")
    first = None
    started = None
    count = 0
    late = 0
    max_lateness = 0.0
    previous_arrival = None
    for record in items:
        if first is None:
            first = record.arrival_ns
            # Loading/seeking to a late segment must not consume its playback
            # budget and turn the first packets into a catch-up burst.
            started = clock()
        if previous_arrival is not None and record.arrival_ns < previous_arrival:
            raise ValueError("arrival timestamps regress inside selected segment")
        previous_arrival = record.arrival_ns
        delay = ((record.arrival_ns - first) / 1e9 if pacing == "arrival" else count / rate) / speed
        target = started + delay
        if not math.isfinite(delay) or not math.isfinite(target):
            raise ValueError("pacing duration is not finite; use a larger speed or rate")
        while True:
            remaining = target - clock()
            if remaining <= 0:
                break
            # Short waits allow interruption even when a capture contains a long gap.
            sleep(min(remaining, 0.05))
        lateness = max(0.0, clock() - target)
        if lateness > 0.001:
            late += 1
        max_lateness = max(max_lateness, lateness)
        send(record.payload)
        count += 1
    return {"sent_records": count, "late_over_1ms": late,
            "max_lateness_seconds": max_lateness,
            "elapsed_seconds": 0.0 if started is None else max(0.0, clock() - started)}


def replay_capture(path: Path, segment_id: int, mode: str, destination: str = "127.0.0.1",
                   port: int = 5000, source_port: int = 5001, pacing: str = "arrival",
                   speed: float = 1.0, rate: float | None = None) -> dict:
    """Preflight the entire capture, then transmit only the requested segment."""
    destination = loopback_address(destination)
    if not (1 <= port <= 65535 and 0 <= source_port <= 65535):
        raise ValueError("port must be 1..65535; source-port must be 0..65535")
    # Validate pacing before any socket is created (including for an empty selection).
    pace_records(iter(()), pacing, speed, rate, lambda _: None)
    path = Path(path)
    report = audit_capture(path)
    if report["status"] == "INVALID_CAPTURE":
        raise ValueError("capture failed audit; run audit for details; nothing was sent")
    if isinstance(segment_id, bool) or segment_id < 0 or segment_id >= len(report["segments"]):
        raise ValueError("segment index is outside audited range")
    segment = report["segments"][segment_id]
    if mode not in ("selftest", "acquisition") or segment["mode"] != mode:
        raise ValueError("explicit --mode does not match selected segment")
    if not segment["replayable"]:
        raise ValueError("selected segment is not replayable")
    duration = ((int(segment["last_arrival_ns"]) - int(segment["first_arrival_ns"])) / 1e9
                if pacing == "arrival" else (segment["records"] - 1) / rate) / speed
    if not math.isfinite(duration):
        raise ValueError("pacing duration is not finite; use a larger speed or rate")
    # Finish the immutable snapshot and its identity check before creating the
    # socket. Never mutate/correct wire counters or reread a live source to send.
    with segment_snapshot(path, segment, report["capture_sha256"]) as snapshot, \
            socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", source_port))
        stats = pace_records(records(snapshot), pacing, speed, rate,
                             lambda payload: sock.sendto(payload, (destination, port)))
        actual_source_port = sock.getsockname()[1]
    return {
        "format": "micarray128-loopback-replay-v1",
        "capture_sha256": report["capture_sha256"],
        "segment": segment,
        "destination": destination,
        "port": port,
        "source_address": "127.0.0.1",
        "source_port": actual_source_port,
        "pacing": pacing,
        "speed": speed,
        "rate": rate,
        "original_payloads_preserved": True,
        "hardware_verified": False,
        "scope": "Loopback software replay only; host arrivals are not audio/video hardware synchronization.",
        **stats,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    audit = sub.add_parser("audit", help="offline structure, session, mode and continuity audit")
    audit.add_argument("path", type=Path)
    audit.add_argument("--output", type=Path, help="new JSON evidence filename; never overwritten")
    replay = sub.add_parser("replay", help="replay exactly one audited segment to IPv4 loopback")
    replay.add_argument("path", type=Path)
    replay.add_argument("--segment", type=int, required=True)
    replay.add_argument("--mode", choices=("selftest", "acquisition"), required=True)
    replay.add_argument("--destination", default="127.0.0.1")
    replay.add_argument("--port", type=int, default=5000)
    replay.add_argument("--source-port", type=int, default=5001)
    replay.add_argument("--pacing", choices=("arrival", "rate"), default="arrival")
    replay.add_argument("--speed", type=float, default=1.0)
    replay.add_argument("--rate", type=float)
    replay.add_argument("--output", type=Path, help="new JSON evidence filename; never overwritten")
    args = parser.parse_args(argv)
    output = None
    try:
        # Reserve evidence path before an optional replay; output conflicts must not send.
        if args.output:
            output = args.output.open("x", encoding="utf-8")
        if args.command == "audit":
            result = audit_capture(args.path)
        else:
            result = replay_capture(args.path, args.segment, args.mode, args.destination,
                                    args.port, args.source_port, args.pacing, args.speed, args.rate)
        payload = json.dumps(result, ensure_ascii=False, indent=2, sort_keys=True) + "\n"
        if output:
            output.write(payload)
        print(payload, end="")
        return 2 if result.get("status") == "INVALID_CAPTURE" else 0
    except (OSError, ValueError) as error:
        print(f"m128_replay: {error}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("m128_replay: interrupted; partial loopback transmission is possible", file=sys.stderr)
        return 130
    finally:
        if output:
            output.close()


if __name__ == "__main__":
    raise SystemExit(main())
