#!/usr/bin/env python3
"""Local dry-run integration tests for dsu_bridge."""

from __future__ import annotations

import socket
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import dsu_test_sender as dsu  # noqa: E402

BRIDGE = ROOT / "build" / "dsu_bridge"
SENDER = ROOT / "tools" / "dsu_test_sender.py"


def free_udp_port() -> int:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


class ProcessCapture:
    def __init__(self, command: list[str]):
        self.proc = subprocess.Popen(
            command,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        self.lines: list[str] = []
        self.lock = threading.Lock()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self) -> None:
        assert self.proc.stdout is not None
        for line in self.proc.stdout:
            with self.lock:
                self.lines.append(line.rstrip("\n"))

    def snapshot(self) -> list[str]:
        with self.lock:
            return list(self.lines)

    def wait_for(
        self, needle: str, *, count: int = 1, timeout: float = 3.0
    ) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if sum(needle in line for line in self.snapshot()) >= count:
                return
            if self.proc.poll() is not None:
                break
            time.sleep(0.01)
        text = "\n".join(self.snapshot())
        raise AssertionError(
            f"timed out waiting for {needle!r} (count={count})\n--- output ---\n{text}"
        )

    def wait_for_all(self, needles: list[str], timeout: float = 3.0) -> None:
        for needle in needles:
            self.wait_for(needle, timeout=timeout)

    def count(self, needle: str) -> int:
        return sum(needle in line for line in self.snapshot())

    def stop(self, timeout: float = 2.0) -> int:
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=timeout)
        self.reader.join(timeout=1.0)
        if self.proc.stdout is not None:
            self.proc.stdout.close()
        return self.proc.returncode


class BridgeTestCase(unittest.TestCase):
    def start_bridge(self, *extra: str) -> tuple[ProcessCapture, int, socket.socket]:
        port = free_udp_port()
        process = ProcessCapture(
            [
                str(BRIDGE),
                "--dry-run",
                "--listen-port",
                str(port),
                *extra,
            ]
        )
        process.wait_for("[bridge] ready")
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(sock.close)
        self.addCleanup(process.stop)
        return process, port, sock

    def send(self, sock: socket.socket, port: int, packet: bytes) -> None:
        sock.sendto(packet, ("127.0.0.1", port))

    def test_protocol_validation_and_dump(self) -> None:
        process, port, sock = self.start_bridge(
            "--dump-all", "--timeout-ms", "200", "--slot", "0"
        )
        neutral = dsu.build_pad_data(counter=1)

        bad_magic = bytearray(neutral)
        bad_magic[0:4] = b"XXXX"
        self.send(sock, port, bytes(bad_magic))
        process.wait_for("[dump] from=127.0.0.1")
        process.wait_for("[drop] bad magic 'XXXX'")

        bad_crc = bytearray(neutral)
        bad_crc[8] ^= 0xFF
        self.send(sock, port, bytes(bad_crc))
        process.wait_for("[drop] bad crc")

        self.send(sock, port, neutral[:60])
        process.wait_for("[drop] truncated datagram")

        bad_declared = dsu.set_declared(neutral, 80, crc_len=96)
        self.send(sock, port, bad_declared)
        process.wait_for("[drop] controller data declared=80 total=96")

        bad_version = bytearray(neutral)
        bad_version[4] = 0xEB
        bad_version[5] = 0x03
        self.send(sock, port, dsu.recompute_crc(bytes(bad_version)))
        process.wait_for("[drop] unsupported protocol version 1003")

        unsupported = bytearray(20)
        dsu._write_prefix(unsupported, dsu.MAGIC_CLIENT, 4, dsu.DEFAULT_UID, 0xDEADBEEF)
        self.send(sock, port, dsu._finish(unsupported))
        process.wait_for("[drop] unsupported message type 0xdeadbeef")

        self.send(sock, port, dsu.build_pad_data(slot=1, counter=2))
        process.wait_for("[drop] slot mismatch got=1 expected=0")

        # Trailing bytes beyond the declared packet length are truncated and accepted.
        self.send(sock, port, neutral + b"\xaa" * 12)
        process.wait_for("[pad] connected slot=0 seq=1")

        rc = process.stop()
        self.assertEqual(rc, 0)
        self.assertGreaterEqual(process.count("[bridge] shutting down"), 1)

    def test_auto_slot_accepts_dsucontroller_slot_one(self) -> None:
        process, port, sock = self.start_bridge("--timeout-ms", "0")
        self.send(
            sock,
            port,
            dsu.build_pad_data(slot=1, counter=1, btn2=0x40),
        )
        process.wait_for("[pad] auto-selected slot=1")
        process.wait_for("[pad] connected slot=1")
        process.wait_for("[key] BTN_SOUTH=1")

        self.send(
            sock,
            port,
            dsu.build_pad_data(slot=0, counter=2, btn2=0x40),
        )
        process.wait_for("[drop] slot mismatch got=0 expected=1")

    def test_dump_rate_limits_identical_packets(self) -> None:
        process, port, sock = self.start_bridge("--dump", "--timeout-ms", "0")
        neutral = dsu.build_pad_data(counter=10)
        self.send(sock, port, neutral)
        process.wait_for("[dump] from=127.0.0.1")
        self.send(sock, port, neutral)
        self.send(sock, port, dsu.build_pad_data(counter=11, btn2=0x40))
        process.wait_for("[dump] suppressed 1 identical datagram(s)")
        process.wait_for("[dump] buttons=0x00,0x40")

    def test_gamepad_axes_buttons_and_digital_fallbacks(self) -> None:
        process, port, sock = self.start_bridge("--timeout-ms", "0")
        self.send(
            sock,
            port,
            dsu.build_pad_data(
                counter=1,
                btn1=0x08 | 0x04 | 0x02 | 0x01,
                btn2=0x80,
                home=1,
                lx=255,
                ly=255,
                rx=0,
                ry=0,
                analog_r2=200,
                analog_l2=100,
            ),
        )
        process.wait_for_all(
            [
                "[key] BTN_NORTH=1",
                "[key] BTN_START=1",
                "[key] BTN_THUMBR=1",
                "[key] BTN_THUMBL=1",
                "[key] BTN_SELECT=1",
                "[key] BTN_MODE=1",
                "[abs] ABS_X=32767",
                "[abs] ABS_Y=32767",
                "[abs] ABS_RX=-32768",
                "[abs] ABS_RY=-32768",
                "[abs] ABS_Z=100",
                "[abs] ABS_RZ=200",
            ]
        )

        # Digital D-pad, shoulder and trigger fallbacks.
        self.send(
            sock,
            port,
            dsu.build_pad_data(
                counter=2,
                btn1=0x80 | 0x10,
                btn2=0x08 | 0x04 | 0x02 | 0x01,
                analog_l2=0,
                analog_r2=0,
            ),
        )
        process.wait_for_all(
            [
                "[key] BTN_NORTH=0",
                "[key] BTN_TL=1",
                "[key] BTN_TR=1",
                "[abs] ABS_HAT0X=-1",
                "[abs] ABS_HAT0Y=-1",
                "[abs] ABS_Z=255",
                "[abs] ABS_RZ=255",
            ]
        )

        # Analog D-pad and analog face-button fallbacks.
        self.send(
            sock,
            port,
            dsu.build_pad_data(
                counter=3,
                btn2=0x08 | 0x04,
                analog_l2=0,
                analog_r2=0,
                analog_dpad=(0, 0, 255, 255),
                analog_face=(0, 255, 0, 0),
            ),
        )
        process.wait_for_all(
            [
                "[abs] ABS_HAT0X=1",
                "[abs] ABS_HAT0Y=-1",
                "[key] BTN_SOUTH=1",
            ]
        )

    def test_canonical_face_layout(self) -> None:
        process, port, sock = self.start_bridge(
            "--timeout-ms", "0", "--face-layout", "canonical"
        )
        self.send(sock, port, dsu.build_pad_data(counter=1, btn2=0x80))
        process.wait_for("[key] BTN_WEST=1")
        self.send(
            sock,
            port,
            dsu.build_pad_data(counter=2, analog_face=(0, 0, 255, 0)),
        )
        process.wait_for_all(["[key] BTN_WEST=0", "[key] BTN_SOUTH=1"])

    def test_motion_scaling_clamping_and_inversion(self) -> None:
        process, port, sock = self.start_bridge("--timeout-ms", "0")
        self.send(
            sock,
            port,
            dsu.build_pad_data(
                counter=1,
                accel=(1.0, -0.5, 0.25),
                gyro=(90.0, -45.0, 180.0),
            ),
        )
        process.wait_for(
            "[motion] raw accel=(8192,-4096,2048) gyro=(92160,-46080,184320)"
        )
        self.send(
            sock,
            port,
            dsu.build_pad_data(
                counter=2,
                accel=(10.0, 0.0, -10.0),
                gyro=(10000.0, -10000.0, 0.0),
            ),
        )
        process.wait_for(
            "[motion] raw accel=(32768,0,-32768) gyro=(2097152,-2097152,0)"
        )
        self.send(
            sock,
            port,
            dsu.build_pad_data(counter=3, accel=(float("nan"), 0.0, 1.0)),
        )
        process.wait_for("[drop] non-finite motion value")

        inverted, inverted_port, inverted_sock = self.start_bridge(
            "--timeout-ms",
            "0",
            "--invert-accel",
            "x,z",
            "--invert-gyro",
            "pitch",
        )
        self.send(
            inverted_sock,
            inverted_port,
            dsu.build_pad_data(
                counter=4,
                accel=(1.0, 0.0, -1.0),
                gyro=(90.0, 0.0, 0.0),
            ),
        )
        inverted.wait_for("[motion] raw accel=(-8192,0,8192) gyro=(-92160,0,0)")

    def test_timeout_release_is_one_shot_and_motion_does_not_extend(self) -> None:
        process, port, sock = self.start_bridge("--timeout-ms", "300")
        self.send(sock, port, dsu.build_pad_data(counter=1))
        process.wait_for("[pad] connected slot=0")
        process.wait_for("[pad] released reason=timeout", timeout=2.0)
        time.sleep(0.4)
        self.assertEqual(process.count("[pad] released reason=timeout"), 1)

        self.send(sock, port, dsu.build_pad_data(counter=2))
        process.wait_for("[pad] connected slot=0", count=2)

        inactive = dsu.build_pad_data(
            counter=3,
            state=0,
            active=0,
            gyro=(10.0, 0.0, 0.0),
        )
        for _ in range(6):
            self.send(sock, port, inactive)
            time.sleep(0.1)
        process.wait_for("[pad] released reason=disconnected")
        process.wait_for("[motion] raw accel=(0,0,8192) gyro=(10240,0,0)")
        self.assertEqual(process.count("[pad] connected slot=0"), 2)
        self.assertEqual(process.count("[pad] released"), 2)

    def test_no_motion_disables_motion_output(self) -> None:
        process, port, sock = self.start_bridge("--no-motion", "--timeout-ms", "0")
        self.send(sock, port, dsu.build_pad_data(counter=1, gyro=(45.0, 0.0, 0.0)))
        process.wait_for("[pad] connected slot=0")
        time.sleep(0.2)
        self.assertEqual(process.count("[motion]"), 0)

    def test_active_polling_against_mock_server(self) -> None:
        mock_port = free_udp_port()
        bridge_port = free_udp_port()
        server = ProcessCapture(
            [
                sys.executable,
                str(SENDER),
                "--serve",
                "--port",
                str(mock_port),
                "--scenario",
                "buttons",
                "--rate",
                "20",
                "--duration",
                "5",
            ]
        )
        self.addCleanup(server.stop)
        server.wait_for("[serve] listening")

        bridge = ProcessCapture(
            [
                str(BRIDGE),
                "--dry-run",
                "--listen-port",
                str(bridge_port),
                "--target",
                "127.0.0.1",
                "--target-port",
                str(mock_port),
                "--timeout-ms",
                "500",
            ]
        )
        self.addCleanup(bridge.stop)
        bridge.wait_for("[net] active polling 127.0.0.1:", timeout=3.0)
        bridge.wait_for("[bridge] ready")
        bridge.wait_for("[pad] connected slot=0", timeout=3.0)
        bridge.wait_for("[key] BTN_SOUTH=1", timeout=3.0)

        server.wait_for(f"registered 127.0.0.1:{bridge_port} slot=0 flags=1")
        server_text = "\n".join(server.snapshot())
        self.assertIn("version request", server_text)
        self.assertIn("list ports [0, 1, 2, 3]", server_text)
        self.assertIn(f"from 127.0.0.1:{bridge_port}", server_text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
