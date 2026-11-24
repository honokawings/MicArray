import argparse
import contextlib
import io
import json
from pathlib import Path
import socket
import tempfile
import unittest

import mvid_tool as mvid


class MvidToolTests(unittest.TestCase):
    def test_header_contract(self):
        self.assertEqual(mvid.HEADER.size, 48)
        pixels = bytes.fromhex("f80007e0001fffff")
        packets = list(mvid.packetize(pixels, 2, 2, 0x12345678, 0xFFFFFFFF, 2**63 + 7))
        header = mvid.parse_packet(packets[0])
        self.assertEqual(packets[0][:8], b"MV01\x01\x30\x01\x03")
        self.assertEqual(header.timestamp_ticks, 2**63 + 7)
        self.assertEqual(header.timestamp_frequency_hz, 0)
        self.assertEqual(header.payload, pixels)

    def test_roundtrip_multiple_chunks(self):
        pixels = mvid.color_bars(320, 3, 2)
        packets = list(mvid.packetize(pixels, 320, 3, 8, 9))
        header, decoded = mvid.validate_fixture(packets)
        self.assertEqual(len(packets), 2)
        self.assertEqual(decoded, pixels)
        self.assertEqual(header.width, 320)
        self.assertEqual(mvid.parse_packet(packets[-1]).flags, 2)

    def test_dimensions_chunk_ids_not_guessed(self):
        for width, height in [(0, 1), (1, 0), (4097, 1), (True, 2)]:
            with self.subTest(width=width, height=height), self.assertRaises(ValueError):
                mvid.color_bars(width, height)
        for kwargs in [dict(chunk_bytes=3), dict(chunk_bytes=1154), dict(stream_id=-1),
                       dict(frame_id=2**32), dict(timestamp_ticks=2**64),
                       dict(timestamp_frequency_hz=-1)]:
            parameters = dict(pixels=b"\0\0", width=1, height=1, stream_id=0, frame_id=0)
            parameters.update(kwargs)
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                list(mvid.packetize(**parameters))

    def test_parse_rejects_invalid_fields(self):
        good = list(mvid.packetize(b"\0" * 8, 2, 2, 1, 1))[0]
        for offset, value in [(0, 0), (4, 2), (5, 47), (6, 2), (7, 7), (7, 1),
                              (25, 0), (27, 0), (29, 3), (31, 7), (35, 1),
                              (39, 6), (47, 1)]:
            raw = bytearray(good)
            raw[offset] = value
            with self.subTest(offset=offset, value=value), self.assertRaises(ValueError):
                mvid.parse_packet(bytes(raw))
        for raw in [b"", good[:-1], good + b"x", b"x" * 1201]:
            with self.assertRaises(ValueError):
                mvid.parse_packet(raw)

    def test_fixture_missing_reordered_duplicate(self):
        packets = list(mvid.packetize(b"\0" * 8, 2, 2, 1, 2, chunk_bytes=2))
        for bad in [[], packets[:-1], packets[1:], [packets[0], packets[2], packets[1], packets[3]],
                    [packets[0], packets[0], *packets[1:]]]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                mvid.validate_fixture(bad)

    def test_manifest_pixel_truth(self):
        pixels = bytes.fromhex("f80007e0001fffff")
        packets = list(mvid.packetize(pixels, 2, 2, 1, 2))
        header, decoded = mvid.validate_fixture(packets)
        manifest = dict(width=2, height=2, stream_id=1, frame_id=2, expected_rgb565_hex=pixels.hex())
        mvid.verify_manifest(header, decoded, manifest)
        for changes in [dict(width=1), dict(frame_id=3), dict(stream_id=True),
                        dict(expected_rgb565_hex="00" * 8), dict(expected_rgb565_hex="bad")]:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                mvid.verify_manifest(header, decoded, manifest | changes)

    def test_loopback_endpoint_only(self):
        self.assertEqual(mvid.endpoint("127.0.0.1", 10001, 10002), ("127.0.0.1", 10001))
        for address in ["192.168.10.2", "0.0.0.0", "::1", "localhost", "224.0.0.1"]:
            with self.subTest(address=address), self.assertRaises(ValueError):
                mvid.endpoint(address, 10001, 10002)
        for ports in [(0, 10001), (10001, 0), (65536, 10002), (10001, 10001)]:
            with self.assertRaises(ValueError):
                mvid.endpoint("127.0.0.1", *ports)

    def test_audit_cli_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture = root / "fixture.hex"
            output = root / "result.json"
            packets = list(mvid.packetize(b"\x12\x34" * 4, 2, 2, 1, 2, chunk_bytes=4))
            fixture.write_text("\n".join(p.hex() for p in packets), encoding="ascii")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(mvid.main(["audit", str(fixture), "--output", str(output)]), 0)
            result = json.loads(output.read_text(encoding="utf-8"))
            self.assertFalse(result["hardware_validated"])
            self.assertEqual(result["datagrams"], 2)
            original = output.read_bytes()
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(mvid.main(["audit", str(fixture), "--output", str(output)]), 2)
            self.assertEqual(output.read_bytes(), original)
            fixture.write_text("not hex", encoding="ascii")
            with self.assertRaises(ValueError):
                mvid.read_fixture(fixture)

    def test_send_fixture_preserves_original_bytes(self):
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "fixture.hex"
            packets = list(mvid.packetize(b"\x12\x34" * 4, 2, 2, 1, 2, chunk_bytes=4))
            fixture.write_text("\n".join(p.hex() for p in packets), encoding="ascii")
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
                receiver.bind(("127.0.0.1", 0))
                receiver.settimeout(2)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
                    reservation.bind(("127.0.0.1", 0))
                    source_port = reservation.getsockname()[1]
                with contextlib.redirect_stdout(io.StringIO()):
                    result = mvid.main(["send-fixture", str(fixture), "--destination", "127.0.0.1",
                                        "--port", str(receiver.getsockname()[1]),
                                        "--source-port", str(source_port)])
                self.assertEqual(result, 0)
                for packet in packets:
                    received, endpoint = receiver.recvfrom(2048)
                    self.assertEqual(received, packet)
                    self.assertEqual(endpoint[1], source_port)

    def test_simulation_invalid_timing_rejected_before_network(self):
        values = dict(destination="127.0.0.1", port=5100, source_port=5101,
                      width=2, height=2, stream_id=1, fps=10.0, seconds=0.1,
                      chunk_bytes=1152, output=None)
        for changes in [dict(fps=float("nan")), dict(fps=0), dict(seconds=float("inf")),
                        dict(seconds=-1), dict(chunk_bytes=3)]:
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                mvid.run_simulation(argparse.Namespace(**(values | changes)))

    def test_simulation_real_loopback(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
            receiver.bind(("127.0.0.1", 0))
            receiver.settimeout(2)
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
                reservation.bind(("127.0.0.1", 0))
                source_port = reservation.getsockname()[1]
            report = mvid.run_simulation(argparse.Namespace(
                destination="127.0.0.1", port=receiver.getsockname()[1],
                source_port=source_port, width=2, height=2, stream_id=123,
                fps=50.0, seconds=0.06, chunk_bytes=1152, output=None))
            self.assertGreaterEqual(report["frames_sent"], 1)
            self.assertEqual(report["frames_sent"], report["datagrams_sent"])
            for frame_id in range(report["frames_sent"]):
                raw, source = receiver.recvfrom(2048)
                header = mvid.parse_packet(raw)
                self.assertEqual(source[1], source_port)
                self.assertEqual(header.stream_id, 123)
                self.assertEqual(header.frame_id, frame_id)
                self.assertEqual(header.payload, mvid.color_bars(2, 2, frame_id))
                self.assertEqual(header.timestamp_frequency_hz, 0)


if __name__ == "__main__":
    unittest.main()
