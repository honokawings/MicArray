"""MVID v1 development sender and offline fixture checker (standard library).

Only loopback UDP destinations are supported. Color bars and replayed RTL bytes
are software evidence, not a camera, board, clock or calibration acceptance.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import ipaddress
import json
import math
from pathlib import Path
import socket
import struct
import sys
import time
from typing import Iterator


HEADER = struct.Struct(">4sBBBBIIQHHHHIIII")
MAX_PAYLOAD = 1152
MAX_FRAME = 32 * 1024 * 1024


@dataclass(frozen=True)
class Packet:
    flags: int
    stream_id: int
    frame_id: int
    timestamp_ticks: int
    width: int
    height: int
    stride_bytes: int
    byte_offset: int
    frame_bytes: int
    timestamp_frequency_hz: int
    payload: bytes


def integer(value: int, low: int, high: int, name: str) -> int:
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"{name} must be an integer in {low}..{high}")
    return value


def dimensions(width: int, height: int) -> int:
    integer(width, 1, 4096, "width")
    integer(height, 1, 4096, "height")
    size = width * height * 2
    if size > MAX_FRAME:
        raise ValueError("frame exceeds 32 MiB")
    return size


def parse_packet(data: bytes) -> Packet:
    if not HEADER.size <= len(data) <= HEADER.size + MAX_PAYLOAD:
        raise ValueError("MVID datagram length outside 48..1200")
    (magic, version, header_size, pixel_format, flags, stream, frame, ticks,
     width, height, stride, payload_size, offset, frame_size, frequency,
     reserved) = HEADER.unpack_from(data)
    if (magic, version, header_size, pixel_format) != (b"MV01", 1, 48, 1):
        raise ValueError("MVID magic/version/header/pixel format mismatch")
    if flags & ~3 or reserved:
        raise ValueError("reserved MVID flags/field")
    if frame_size != dimensions(width, height) or stride != width * 2:
        raise ValueError("MVID frame dimensions/stride mismatch")
    if not 0 < payload_size <= MAX_PAYLOAD or payload_size % 2:
        raise ValueError("MVID payload must contain 1..576 whole RGB565 pixels")
    if len(data) != HEADER.size + payload_size:
        raise ValueError("MVID payload size mismatch")
    if offset % 2 or offset + payload_size > frame_size:
        raise ValueError("MVID offset outside frame")
    expected_flags = int(offset == 0) | (int(offset + payload_size == frame_size) << 1)
    if flags != expected_flags:
        raise ValueError("MVID START/END flags disagree with offsets")
    return Packet(flags, stream, frame, ticks, width, height, stride, offset,
                  frame_size, frequency, data[HEADER.size:])


def packetize(pixels: bytes, width: int, height: int, stream_id: int,
              frame_id: int, timestamp_ticks: int = 0,
              timestamp_frequency_hz: int = 0,
              chunk_bytes: int = MAX_PAYLOAD) -> Iterator[bytes]:
    size = dimensions(width, height)
    if len(pixels) != size:
        raise ValueError("RGB565 input length differs from width*height*2")
    integer(stream_id, 0, 0xFFFFFFFF, "stream_id")
    integer(frame_id, 0, 0xFFFFFFFF, "frame_id")
    integer(timestamp_ticks, 0, 0xFFFFFFFFFFFFFFFF, "timestamp_ticks")
    integer(timestamp_frequency_hz, 0, 0xFFFFFFFF, "timestamp_frequency_hz")
    integer(chunk_bytes, 2, MAX_PAYLOAD, "chunk_bytes")
    if chunk_bytes % 2:
        raise ValueError("chunk_bytes must be even")
    for offset in range(0, size, chunk_bytes):
        payload = pixels[offset:offset + chunk_bytes]
        flags = int(offset == 0) | (int(offset + len(payload) == size) << 1)
        yield HEADER.pack(b"MV01", 1, HEADER.size, 1, flags, stream_id, frame_id,
                          timestamp_ticks, width, height, width * 2, len(payload),
                          offset, size, timestamp_frequency_hz, 0) + payload


def color_bars(width: int, height: int, frame_id: int = 0) -> bytes:
    dimensions(width, height)
    colors = (0xF800, 0xFFE0, 0x07E0, 0x07FF, 0x001F, 0xF81F, 0xFFFF, 0x0000)
    row = b"".join(struct.pack(">H", colors[(x * 8 // width + frame_id) % 8])
                   for x in range(width))
    return row * height


def read_fixture(path: Path) -> list[bytes]:
    # Maximum legal frame plus packet overhead is <34 MiB; text uses twice
    # those bytes. Refuse unbounded input before materializing lines.
    if path.stat().st_size > 70 * 1024 * 1024:
        raise ValueError("MVID hex fixture exceeds bounded one-frame input")
    datagrams: list[bytes] = []
    with path.open("r", encoding="ascii") as source:
        for line_number, line in enumerate(source, 1):
            value = line.strip()
            if not value or value.startswith("#"):
                continue
            if len(value) % 2 or any(c not in "0123456789abcdefABCDEF" for c in value):
                raise ValueError(f"invalid hex at line {line_number}")
            if len(value) > 2 * (HEADER.size + MAX_PAYLOAD):
                raise ValueError(f"oversized datagram at line {line_number}")
            raw = bytes.fromhex(value)
            parse_packet(raw)
            datagrams.append(raw)
    validate_fixture(datagrams)
    return datagrams


def validate_fixture(datagrams: list[bytes]) -> tuple[Packet, bytes]:
    if not datagrams:
        raise ValueError("empty MVID fixture")
    first = parse_packet(datagrams[0])
    if first.byte_offset != 0:
        raise ValueError("fixture must start at offset zero")
    pixels = bytearray()
    identity = (first.stream_id, first.frame_id, first.timestamp_ticks, first.width,
                first.height, first.frame_bytes, first.timestamp_frequency_hz)
    for raw in datagrams:
        packet = parse_packet(raw)
        current = (packet.stream_id, packet.frame_id, packet.timestamp_ticks, packet.width,
                   packet.height, packet.frame_bytes, packet.timestamp_frequency_hz)
        if identity != current or packet.byte_offset != len(pixels):
            raise ValueError("fixture frame metadata or contiguous offset changed")
        pixels.extend(packet.payload)
    if len(pixels) != first.frame_bytes:
        raise ValueError("fixture is an incomplete frame")
    return first, bytes(pixels)


def verify_manifest(header: Packet, pixels: bytes, manifest: dict) -> None:
    if not isinstance(manifest, dict):
        raise ValueError("fixture manifest must be a JSON object")
    for key in ("width", "height", "stream_id", "frame_id"):
        if type(manifest.get(key)) is not int or manifest[key] != getattr(header, key):
            raise ValueError(f"fixture manifest {key} mismatch")
    expected = manifest.get("expected_rgb565_hex")
    if not isinstance(expected, str) or len(expected) != len(pixels) * 2:
        raise ValueError("manifest must contain complete expected_rgb565_hex")
    if any(c not in "0123456789abcdefABCDEF" for c in expected) or bytes.fromhex(expected) != pixels:
        raise ValueError("fixture pixels differ from manifest")


def loopback(value: str) -> str:
    address = ipaddress.ip_address(value)
    if address.version != 4 or not address.is_loopback:
        raise ValueError("Only explicit IPv4 loopback destinations are supported")
    return str(address)


def endpoint(destination: str, port: int, source_port: int) -> tuple[str, int]:
    address = loopback(destination)
    integer(port, 1, 65535, "destination port")
    integer(source_port, 1, 65535, "source port")
    if port == source_port:
        raise ValueError("source and destination ports must differ")
    return address, port


def write_report(path: Path | None, report: dict) -> None:
    text = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if path is not None:
        with path.open("x", encoding="utf-8") as target:
            target.write(text)
    print(text, end="")


def ensure_report_path(path: Path | None) -> None:
    if path is not None:
        if path.exists():
            raise FileExistsError(f"refusing to replace report: {path}")
        if not path.parent.is_dir():
            raise ValueError(f"report parent directory does not exist: {path.parent}")


def fixture_report(path: Path, header: Packet, packets: int) -> dict:
    return {"format": "mvid-tool-report-v1", "mode": "fixture-audit",
            "fixture": str(path.resolve()), "datagrams": packets,
            "width": header.width, "height": header.height,
            "stream_id": header.stream_id, "frame_id": header.frame_id,
            "timestamp_ticks": str(header.timestamp_ticks),
            "timestamp_frequency_hz": header.timestamp_frequency_hz,
            "pixel_format": "rgb565be", "complete": True,
            "hardware_validated": False, "exposure_time_verified": False,
            "audio_video_sync_verified": False}


def run_simulation(args: argparse.Namespace) -> dict:
    target = endpoint(args.destination, args.port, args.source_port)
    dimensions(args.width, args.height)
    integer(args.stream_id, 0, 0xFFFFFFFF, "stream_id")
    if not math.isfinite(args.fps) or not 0 < args.fps <= 120:
        raise ValueError("fps must be finite and in (0,120]")
    if not math.isfinite(args.seconds) or not 0 < args.seconds <= 3600:
        raise ValueError("seconds must be finite and in (0,3600]")
    integer(args.chunk_bytes, 2, MAX_PAYLOAD, "chunk_bytes")
    if args.chunk_bytes % 2:
        raise ValueError("chunk_bytes must be even")
    ensure_report_path(args.output)
    frames = 0
    datagrams = 0
    payload_bytes = 0
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as connection:
        connection.bind(("127.0.0.1", args.source_port))
        start = time.monotonic()
        while time.monotonic() - start < args.seconds:
            deadline = start + frames / args.fps
            remaining = deadline - time.monotonic()
            if remaining > 0:
                time.sleep(min(remaining, max(0, start + args.seconds - time.monotonic())))
            if time.monotonic() - start >= args.seconds:
                break
            pixels = color_bars(args.width, args.height, frames)
            for raw in packetize(pixels, args.width, args.height, args.stream_id,
                                 frames & 0xFFFFFFFF, frames, 0, args.chunk_bytes):
                sent = connection.sendto(raw, target)
                if sent != len(raw):
                    raise OSError("partial UDP datagram write")
                datagrams += 1
                payload_bytes += sent
            frames += 1
        elapsed = time.monotonic() - start
    return {"format": "mvid-tool-report-v1", "mode": "synthetic-color-bars",
            "destination": f"{target[0]}:{target[1]}",
            "source": f"127.0.0.1:{args.source_port}",
            "stream_id": args.stream_id, "width": args.width, "height": args.height,
            "requested_fps": args.fps, "requested_seconds": args.seconds,
            "elapsed_seconds": elapsed, "frames_sent": frames,
            "datagrams_sent": datagrams, "udp_payload_bytes_sent": payload_bytes,
            "timestamp_ticks_meaning": "synthetic frame index; frequency unknown",
            "complete": True, "receiver_delivery_verified": False,
            "hardware_validated": False, "audio_video_sync_verified": False,
            "calibration_validated": False}


def parser() -> argparse.ArgumentParser:
    command = argparse.ArgumentParser(description=__doc__)
    actions = command.add_subparsers(dest="command", required=True)
    simulate = actions.add_parser("simulate", help="send synthetic RGB565 color bars to loopback")
    simulate.add_argument("--width", required=True, type=int)
    simulate.add_argument("--height", required=True, type=int)
    simulate.add_argument("--fps", required=True, type=float)
    simulate.add_argument("--seconds", required=True, type=float)
    simulate.add_argument("--stream-id", required=True, type=lambda v: int(v, 0))
    simulate.add_argument("--chunk-bytes", type=int, default=MAX_PAYLOAD)
    for name in ("audit", "send-fixture"):
        action = actions.add_parser(name, help="validate one complete frame from hexadecimal datagrams")
        action.add_argument("file", type=Path)
        action.add_argument("--manifest", type=Path)
    for name in ("simulate", "send-fixture"):
        action = actions.choices[name]
        action.add_argument("--destination", required=True)
        action.add_argument("--port", required=True, type=int)
        action.add_argument("--source-port", required=True, type=int)
    for action in actions.choices.values():
        action.add_argument("--output", type=Path)
    return command


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    try:
        ensure_report_path(args.output)
        if args.command == "simulate":
            report = run_simulation(args)
        else:
            datagrams = read_fixture(args.file)
            header, pixels = validate_fixture(datagrams)
            if args.manifest is not None:
                with args.manifest.open("r", encoding="utf-8-sig") as source:
                    verify_manifest(header, pixels, json.load(source))
            report = fixture_report(args.file, header, len(datagrams))
            report["pixel_truth_manifest_checked"] = args.manifest is not None
            if args.command == "send-fixture":
                target = endpoint(args.destination, args.port, args.source_port)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as connection:
                    connection.bind(("127.0.0.1", args.source_port))
                    for raw in datagrams:
                        if connection.sendto(raw, target) != len(raw):
                            raise OSError("partial UDP datagram write")
                report.update(mode="fixture-loopback-replay", original_bytes_preserved=True,
                              receiver_delivery_verified=False, destination=f"{target[0]}:{target[1]}",
                              source=f"127.0.0.1:{args.source_port}")
        write_report(args.output, report)
        return 0
    except (ValueError, OSError, UnicodeError, json.JSONDecodeError) as error:
        print(f"MVID: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
