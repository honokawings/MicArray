"""Offline evidence and loopback-only replay regression checks."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import socket
import struct
import tempfile
import unittest
from unittest.mock import patch

import m128_replay as replay
import m128_tool as protocol


class FakeClock:
    def __init__(self):
        self.now = 0.0
        self.sleeps = []

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds


class ReplayTests(unittest.TestCase):
    def setUp(self):
        # Keep all generated tests under the independent D: project.
        self.temp = tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parents[3])
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name) / "capture.m128"

    def capture(self, entries):
        self.path.write_bytes(replay.MAGIC + b"".join(
            struct.pack(">QQ", arrival, run) + payload for arrival, run, payload in entries))
        return self.path

    def test_real_rtl_fixture_and_deterministic_audit(self):
        fixture = (protocol.ROOT / "tests/fixtures/selftest_packet_v1.bin").read_bytes()
        self.capture([(2 ** 63 + 17, 2 ** 53 + 1, fixture)])
        result = replay.audit_capture(self.path)
        self.assertEqual(result, replay.audit_capture(self.path))
        self.assertEqual(result["status"], "VALID_CAPTURE")
        self.assertEqual(result["selftest_records"], 1)
        self.assertEqual(result["selftest_mismatching_frames"], 0)
        self.assertEqual(result["segments"][0]["run_id"], str(2 ** 53 + 1))
        self.assertFalse(result["segments"][0]["eligible_for_localization"])
        self.assertIsNone(result["channel_mapping"])

    def test_empty_and_bad_magic_are_invalid(self):
        for data in (b"", replay.MAGIC, b"NOTACAP!" + bytes(1224)):
            self.path.write_bytes(data)
            self.assertEqual(replay.audit_capture(self.path)["status"], "INVALID_CAPTURE")

    def test_truncated_and_invalid_record_do_not_bridge_continuity(self):
        self.capture([(100, 1, protocol.make_packet(0)),
                      (200, 1, protocol.make_packet(1, flags=0x20)),
                      (300, 1, protocol.make_packet(2))])
        result = replay.audit_capture(self.path)
        self.assertEqual(result["invalid_records"], 1)
        self.assertEqual(result["status"], "INVALID_CAPTURE")
        self.assertEqual(result["segments"][1]["boundary_reasons"], ["after_invalid_record"])
        with self.path.open("ab") as output:
            output.write(b"unfinished")
        result = replay.audit_capture(self.path)
        self.assertFalse(result["complete"])
        self.assertIn("truncated record 3", result["errors"][-1]["error"])

    def test_gap_duplicate_reorder_each_start_new_segment(self):
        self.capture([(index * 100, 1, protocol.make_packet(sequence))
                      for index, sequence in enumerate((0, 2, 2, 1, 2))])
        result = replay.audit_capture(self.path)
        self.assertEqual(result["status"], "VALID_CAPTURE_WITH_BOUNDARIES")
        self.assertEqual(result["sequence_boundary_count"], 3)
        self.assertEqual(result["frame_boundary_count"], 3)
        self.assertEqual([s["records"] for s in result["segments"]], [1, 1, 1, 2])

    def test_run_epoch_mode_and_arrival_boundaries(self):
        self.capture([(100, 1, protocol.make_packet(0)),
                      (200, 2, protocol.make_packet(0)),
                      (300, 2, protocol.make_packet(0, epoch=2)),
                      (400, 2, protocol.make_packet(1, epoch=2, flags=0)),
                      (350, 2, protocol.make_packet(2, epoch=2, flags=0))])
        result = replay.audit_capture(self.path)
        self.assertEqual([s["boundary_reasons"] for s in result["segments"]],
                         [["capture_start"], ["run_changed"], ["epoch_changed"],
                          ["mode_changed"], ["arrival_regressed"]])
        self.assertEqual(result["sequence_boundary_count"], 0)
        self.assertEqual(result["arrival_regressions"], 1)
        self.assertEqual(result["acquisition_records"], 2)
        self.assertFalse(result["hardware_verified"])

    def test_wraparound_and_same_arrival_are_valid(self):
        self.capture([(100, 1, protocol.make_packet(protocol.MASK64, frame_id=protocol.MASK64 - 2)),
                      (100, 1, protocol.make_packet(0, frame_id=0))])
        result = replay.audit_capture(self.path)
        self.assertEqual(result["status"], "VALID_CAPTURE")
        self.assertEqual(result["segments"][0]["records"], 2)

    def test_internal_frame_error_is_not_replayable(self):
        bad = bytearray(protocol.make_packet(1))
        struct.pack_into(">Q", bad, 424, 999)
        self.capture([(100, 1, protocol.make_packet(0)), (200, 1, bytes(bad)),
                      (300, 1, protocol.make_packet(2))])
        result = replay.audit_capture(self.path)
        self.assertEqual(result["status"], "INVALID_CAPTURE")
        self.assertEqual(result["internal_frame_errors"], 2)
        self.assertEqual(len(result["segments"]), 3)
        self.assertFalse(result["segments"][1]["replayable"])

    def test_selftest_mismatch_and_faults_remain_visible(self):
        bad = bytearray(protocol.make_packet(0, flags=0x30))
        bad[40] ^= 1
        self.capture([(100, 1, bytes(bad))])
        result = replay.audit_capture(self.path)
        self.assertEqual(result["selftest_mismatching_frames"], 1)
        self.assertEqual(result["error_flag_records"], 1)
        self.assertEqual(result["segments"][0]["flags_or"], 0x30)
        self.assertFalse(result["segments"][0]["eligible_for_localization"])

    def test_arrival_pacing_and_speed_preserve_packet_bytes(self):
        clock = FakeClock()
        payloads = [protocol.make_packet(i) for i in range(3)]
        items = [replay.CaptureRecord(i, 1000000000 + t, 1, payloads[i])
                 for i, t in enumerate((0, 200000000, 200000000))]
        sent = []
        result = replay.pace_records(iter(items), "arrival", 2, None,
                                    lambda p: sent.append((clock.now, p)), clock.clock, clock.sleep)
        self.assertEqual([p for _, p in sent], payloads)
        self.assertEqual([t for t, _ in sent], [0.0, 0.1, 0.1])
        self.assertEqual(result["sent_records"], 3)
        self.assertLessEqual(max(clock.sleeps), 0.05)

    def test_fixed_rate_pacing_is_independent_of_arrival_spacing(self):
        clock = FakeClock()
        items = [replay.CaptureRecord(i, i * 100, 1, b"packet") for i in range(3)]
        sent = []
        replay.pace_records(iter(items), "rate", 1, 20,
                            lambda p: sent.append(clock.now), clock.clock, clock.sleep)
        self.assertEqual(sent, [0.0, 0.05, 0.1])

    def test_time_to_load_first_selected_record_does_not_create_burst(self):
        clock = FakeClock()

        def slow_selection():
            clock.now += 0.25
            yield replay.CaptureRecord(0, 1000000000, 1, b"first")
            yield replay.CaptureRecord(1, 1100000000, 1, b"second")

        sent = []
        result = replay.pace_records(slow_selection(), "arrival", 1, None,
                                    lambda p: sent.append(clock.now), clock.clock, clock.sleep)
        self.assertEqual(sent, [0.25, 0.35])
        self.assertAlmostEqual(result["elapsed_seconds"], 0.1)

    def test_invalid_pacing_rejected_even_for_empty_stream(self):
        for pacing, speed, rate in (("bad", 1, None), ("arrival", 0, None),
                                    ("arrival", float("nan"), None), ("rate", 1, None),
                                    ("rate", 1, -1), ("rate", 1, float("inf")),
                                    ("arrival", 1, 16000)):
            with self.assertRaises(ValueError):
                replay.pace_records(iter(()), pacing, speed, rate, lambda _: None)

    def test_nonfinite_computed_pacing_duration_rejected(self):
        self.capture([(0, 1, protocol.make_packet(0)),
                      (1000000000, 1, protocol.make_packet(1))])
        with patch.object(replay.socket, "socket") as sock:
            for pacing, speed, rate in (("arrival", 5e-324, None), ("rate", 1, 5e-324)):
                with self.assertRaisesRegex(ValueError, "pacing duration is not finite"):
                    replay.replay_capture(self.path, 0, "selftest", pacing=pacing,
                                           speed=speed, rate=rate)
            sock.assert_not_called()
        clock = FakeClock()
        items = [replay.CaptureRecord(0, 0, 1, b"first"),
                 replay.CaptureRecord(1, 1000000000, 1, b"second")]
        with self.assertRaisesRegex(ValueError, "pacing duration is not finite"):
            replay.pace_records(iter(items), "arrival", 5e-324, None,
                                lambda _: None, clock.clock, clock.sleep)

    def test_nonloopback_and_hostnames_rejected_before_socket(self):
        self.capture([(100, 1, protocol.make_packet(0))])
        with patch.object(replay.socket, "socket") as sock:
            for address in ("192.168.10.2", "0.0.0.0", "localhost", "::1", "example.com"):
                with self.assertRaises(ValueError):
                    replay.replay_capture(self.path, 0, "selftest", address)
            sock.assert_not_called()

    def test_mode_segment_and_capture_errors_do_not_send(self):
        self.capture([(100, 1, protocol.make_packet(0))])
        with patch.object(replay.socket, "socket") as sock:
            for segment, mode in ((-1, "selftest"), (1, "selftest"), (0, "acquisition")):
                with self.assertRaises(ValueError):
                    replay.replay_capture(self.path, segment, mode)
            self.path.write_bytes(replay.MAGIC + b"truncated")
            with self.assertRaises(ValueError):
                replay.replay_capture(self.path, 0, "selftest")
            sock.assert_not_called()

    def test_source_changes_after_audit_are_rejected_before_socket(self):
        self.capture([(100, 1, protocol.make_packet(0))])
        original_audit = replay.audit_capture

        def replace_after_audit(path):
            result = original_audit(path)
            self.capture([(100, 1, protocol.make_packet(0, flags=0))])
            return result

        with patch.object(replay, "audit_capture", side_effect=replace_after_audit), \
                patch.object(replay.socket, "socket") as sock:
            with self.assertRaisesRegex(ValueError, "changed during audit"):
                replay.replay_capture(self.path, 0, "selftest")
            sock.assert_not_called()

    def test_snapshot_preserves_selected_bytes_after_source_replacement(self):
        original = protocol.make_packet(0)
        self.capture([(100, 1, original), (200, 2, protocol.make_packet(1))])
        result = replay.audit_capture(self.path)
        with replay.segment_snapshot(self.path, result["segments"][0],
                                     result["capture_sha256"]) as snapshot:
            self.capture([(300, 3, protocol.make_packet(2, flags=0))])
            frozen = list(replay.records(snapshot))
        self.assertEqual(len(frozen), 1)
        self.assertEqual(frozen[0].payload, original)

    def test_selected_segment_only_over_actual_loopback(self):
        packets = [protocol.make_packet(0), protocol.make_packet(1),
                   protocol.make_packet(0, epoch=2)]
        self.capture([(0, 1, packets[0]), (1, 1, packets[1]), (2, 2, packets[2])])
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
            receiver.bind(("127.0.0.1", 0))
            receiver.settimeout(1)
            result = replay.replay_capture(self.path, 0, "selftest",
                                           port=receiver.getsockname()[1], source_port=0)
            received = [receiver.recvfrom(2048)[0] for _ in range(2)]
            self.assertEqual(received, packets[:2])
            self.assertEqual(result["sent_records"], 2)
            receiver.settimeout(0.05)
            with self.assertRaises(socket.timeout):
                receiver.recvfrom(2048)

    def test_cli_errors_nonzero_and_output_never_overwritten(self):
        self.capture([(0, 1, protocol.make_packet(0))])
        output = Path(self.temp.name) / "audit.json"
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            self.assertEqual(replay.main(["audit", str(self.path), "--output", str(output)]), 0)
            before = output.read_bytes()
            self.assertEqual(replay.main(["audit", str(self.path), "--output", str(output)]), 2)
            self.assertEqual(output.read_bytes(), before)
            self.assertEqual(json.loads(before)["status"], "VALID_CAPTURE")
            self.path.write_bytes(replay.MAGIC)
            self.assertEqual(replay.main(["audit", str(self.path)]), 2)
            self.assertEqual(replay.main(["audit", str(Path(self.temp.name) / "missing")]), 2)


if __name__ == "__main__":
    unittest.main()
