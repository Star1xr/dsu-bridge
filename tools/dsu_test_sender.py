#!/usr/bin/env python3
"""Synthetic DSU/Cemuhook packet sender and mock server for dsu_bridge tests."""

from __future__ import annotations

import argparse
import os
import select
import socket
import struct
import sys
import time
import zlib
from dataclasses import dataclass
from typing import Iterable

PROTOCOL_VERSION = 1001
DEFAULT_PORT = 26760
DEFAULT_SERVE_PORT = 26761
DEFAULT_UID = 0x13572468

MAGIC_CLIENT = b"DSUC"
MAGIC_SERVER = b"DSUS"

TYPE_VERSION = 0x100000
TYPE_LIST_PORTS = 0x100001
TYPE_PAD_DATA = 0x100002

HEADER_SIZE = 16
PAD_PACKET_SIZE = 100
PAD_DECLARED_LEN = PAD_PACKET_SIZE - HEADER_SIZE
ZERO_MAC = b"\x00" * 6


def _write_prefix(
    buf: bytearray,
    magic: bytes,
    declared_len: int,
    uid: int,
    msg_type: int,
    version: int = PROTOCOL_VERSION,
) -> None:
    buf[0:4] = magic
    struct.pack_into("<HH", buf, 4, version, declared_len)
    struct.pack_into("<I", buf, 8, 0)
    struct.pack_into("<I", buf, 12, uid & 0xFFFFFFFF)
    struct.pack_into("<I", buf, 16, msg_type & 0xFFFFFFFF)


def _finish(buf: bytearray) -> bytes:
    struct.pack_into("<I", buf, 8, 0)
    struct.pack_into("<I", buf, 8, zlib.crc32(buf) & 0xFFFFFFFF)
    return bytes(buf)


def recompute_crc(packet: bytes, crc_len: int | None = None) -> bytes:
    buf = bytearray(packet)
    length = len(buf) if crc_len is None else crc_len
    struct.pack_into("<I", buf, 8, 0)
    struct.pack_into("<I", buf, 8, zlib.crc32(buf[:length]) & 0xFFFFFFFF)
    return bytes(buf)


def set_declared(packet: bytes, declared: int, crc_len: int | None = None) -> bytes:
    buf = bytearray(packet)
    struct.pack_into("<H", buf, 6, declared)
    return recompute_crc(bytes(buf), crc_len=crc_len)


def build_version_request(uid: int = DEFAULT_UID) -> bytes:
    buf = bytearray(20)
    _write_prefix(buf, MAGIC_CLIENT, 4, uid, TYPE_VERSION)
    return _finish(buf)


def build_version_response(
    uid: int = DEFAULT_UID, version: int = PROTOCOL_VERSION
) -> bytes:
    buf = bytearray(24)
    _write_prefix(buf, MAGIC_SERVER, 8, uid, TYPE_VERSION)
    struct.pack_into("<HH", buf, 20, version, 0)
    return _finish(buf)


def build_list_ports(
    uid: int = DEFAULT_UID, slots: Iterable[int] = (0, 1, 2, 3)
) -> bytes:
    slot_list = list(slots)
    if len(slot_list) > 4:
        raise ValueError("DSU supports at most four slots")
    buf = bytearray(28)
    _write_prefix(buf, MAGIC_CLIENT, 12, uid, TYPE_LIST_PORTS)
    struct.pack_into("<I", buf, 20, len(slot_list))
    for index, slot in enumerate(slot_list):
        buf[24 + index] = slot & 0xFF
    return _finish(buf)


def build_pad_data_request(
    uid: int = DEFAULT_UID,
    slot: int = 0,
    flags: int = 1,
    mac: bytes = ZERO_MAC,
) -> bytes:
    if len(mac) != 6:
        raise ValueError("MAC must be 6 bytes")
    buf = bytearray(28)
    _write_prefix(buf, MAGIC_CLIENT, 12, uid, TYPE_PAD_DATA)
    buf[20] = flags & 0xFF
    buf[21] = slot & 0xFF
    buf[22:28] = mac
    return _finish(buf)


def build_port_info(
    uid: int = DEFAULT_UID,
    slot: int = 0,
    state: int = 2,
    model: int = 2,
    connection: int = 2,
    mac: bytes = ZERO_MAC,
    battery: int = 5,
) -> bytes:
    if len(mac) != 6:
        raise ValueError("MAC must be 6 bytes")
    buf = bytearray(32)
    _write_prefix(buf, MAGIC_SERVER, 16, uid, TYPE_LIST_PORTS)
    buf[20] = slot & 0xFF
    buf[21] = state & 0xFF
    buf[22] = model & 0xFF
    buf[23] = connection & 0xFF
    buf[24:30] = mac
    buf[30] = battery & 0xFF
    buf[31] = 0
    return _finish(buf)


def build_pad_data(
    *,
    slot: int = 0,
    state: int = 2,
    model: int = 2,
    connection: int = 2,
    mac: bytes = ZERO_MAC,
    battery: int = 5,
    active: int = 1,
    counter: int = 0,
    btn1: int = 0,
    btn2: int = 0,
    home: int = 0,
    touch: int = 0,
    lx: int = 128,
    ly: int = 128,
    rx: int = 128,
    ry: int = 128,
    analog_dpad: tuple[int, int, int, int] = (0, 0, 0, 0),
    analog_face: tuple[int, int, int, int] = (0, 0, 0, 0),
    analog_r1: int = 0,
    analog_l1: int = 0,
    analog_r2: int = 0,
    analog_l2: int = 0,
    touch1: tuple[int, int, int, int] = (0, 0, 0, 0),
    touch2: tuple[int, int, int, int] = (0, 0, 0, 0),
    motion_ts: int = 0,
    accel: tuple[float, float, float] = (0.0, 0.0, 1.0),
    gyro: tuple[float, float, float] = (0.0, 0.0, 0.0),
    uid: int = DEFAULT_UID,
) -> bytes:
    if len(mac) != 6:
        raise ValueError("MAC must be 6 bytes")
    buf = bytearray(PAD_PACKET_SIZE)
    _write_prefix(buf, MAGIC_SERVER, PAD_DECLARED_LEN, uid, TYPE_PAD_DATA)
    buf[20] = slot & 0xFF
    buf[21] = state & 0xFF
    buf[22] = model & 0xFF
    buf[23] = connection & 0xFF
    buf[24:30] = mac
    buf[30] = battery & 0xFF
    buf[31] = active & 0xFF
    struct.pack_into("<I", buf, 32, counter & 0xFFFFFFFF)
    buf[36] = btn1 & 0xFF
    buf[37] = btn2 & 0xFF
    buf[38] = home & 0xFF
    buf[39] = touch & 0xFF
    buf[40] = lx & 0xFF
    buf[41] = ly & 0xFF
    buf[42] = rx & 0xFF
    buf[43] = ry & 0xFF
    buf[44:48] = bytes(value & 0xFF for value in analog_dpad)
    buf[48:52] = bytes(value & 0xFF for value in analog_face)
    buf[52] = analog_r1 & 0xFF
    buf[53] = analog_l1 & 0xFF
    buf[54] = analog_r2 & 0xFF
    buf[55] = analog_l2 & 0xFF
    struct.pack_into(
        "<BBHH",
        buf,
        56,
        int(touch1[0]) & 0xFF,
        int(touch1[1]) & 0xFF,
        int(touch1[2]) & 0xFFFF,
        int(touch1[3]) & 0xFFFF,
    )
    struct.pack_into(
        "<BBHH",
        buf,
        62,
        int(touch2[0]) & 0xFF,
        int(touch2[1]) & 0xFF,
        int(touch2[2]) & 0xFFFF,
        int(touch2[3]) & 0xFFFF,
    )
    struct.pack_into("<Q", buf, 68, motion_ts & 0xFFFFFFFFFFFFFFFF)
    struct.pack_into(
        "<fff", buf, 76, float(accel[0]), float(accel[1]), float(accel[2])
    )
    struct.pack_into(
        "<fff", buf, 88, float(gyro[0]), float(gyro[1]), float(gyro[2])
    )
    return _finish(buf)


@dataclass
class ParsedPacket:
    magic: bytes
    version: int
    declared_len: int
    uid: int
    msg_type: int
    data: bytes


def parse_packet(datagram: bytes) -> ParsedPacket:
    if len(datagram) < 20:
        raise ValueError(f"truncated header ({len(datagram)} bytes)")
    magic = datagram[:4]
    version, declared_len = struct.unpack_from("<HH", datagram, 4)
    expected = HEADER_SIZE + declared_len
    if len(datagram) < expected:
        raise ValueError(
            f"truncated datagram: received {len(datagram)}, expected {expected}"
        )
    packet = bytearray(datagram[:expected])
    got_crc = struct.unpack_from("<I", packet, 8)[0]
    packet[8:12] = b"\x00\x00\x00\x00"
    computed_crc = zlib.crc32(packet) & 0xFFFFFFFF
    if got_crc != computed_crc:
        raise ValueError(
            f"bad crc: got 0x{got_crc:08x}, expected 0x{computed_crc:08x}"
        )
    uid, msg_type = struct.unpack_from("<II", packet, 12)
    return ParsedPacket(magic, version, declared_len, uid, msg_type, bytes(packet))


def _layout_face_maps(layout: str) -> tuple[dict[str, int], dict[str, int]]:
    if layout == "ds4":
        bits = {"X": 0x80, "A": 0x40, "B": 0x20, "Y": 0x10}
        analog_index = {"X": 0, "A": 1, "B": 2, "Y": 3}
    else:
        bits = {"Y": 0x80, "B": 0x40, "A": 0x20, "X": 0x10}
        analog_index = {"Y": 0, "B": 1, "A": 2, "X": 3}
    return bits, analog_index


@dataclass
class Frame:
    label: str
    duration: float
    kwargs: dict


def _frame(label: str, duration: float = 0.5, **kwargs) -> Frame:
    return Frame(label=label, duration=duration, kwargs=kwargs)


def _with_analog_face(index: int) -> tuple[int, int, int, int]:
    values = [0, 0, 0, 0]
    values[index] = 255
    return (values[0], values[1], values[2], values[3])


def _malformed_frames() -> list[Frame]:
    base = build_pad_data(counter=9001)
    bad_magic = bytearray(base)
    bad_magic[0:4] = b"XXXX"
    bad_crc = bytearray(base)
    bad_crc[8] ^= 0xFF
    bad_version = bytearray(base)
    struct.pack_into("<H", bad_version, 4, PROTOCOL_VERSION + 1)
    bad_version_bytes = recompute_crc(bytes(bad_version))
    unsupported = bytearray(20)
    _write_prefix(unsupported, MAGIC_CLIENT, 4, DEFAULT_UID, 0xDEADBEEF)
    unsupported_bytes = _finish(unsupported)
    bad_declared = set_declared(base, 80, crc_len=96)
    slot_mismatch = build_pad_data(slot=1, counter=9002)
    nan_motion = build_pad_data(
        counter=9003,
        accel=(float("nan"), 0.0, 1.0),
        gyro=(0.0, 0.0, 0.0),
    )
    return [
        Frame("malformed bad magic", 0.25, {"_raw": bytes(bad_magic)}),
        Frame("malformed bad crc", 0.25, {"_raw": bytes(bad_crc)}),
        Frame("malformed truncated", 0.25, {"_raw": base[:60]}),
        Frame("malformed bad declared", 0.25, {"_raw": bad_declared}),
        Frame("malformed bad version", 0.25, {"_raw": bad_version_bytes}),
        Frame("malformed unsupported type", 0.25, {"_raw": unsupported_bytes}),
        Frame("malformed slot mismatch", 0.25, {"_raw": slot_mismatch}),
        Frame("malformed non-finite motion", 0.25, {"_raw": nan_motion}),
    ]


def scenario_frames(scenario: str, layout: str = "ds4") -> list[Frame]:
    bits, analog_index = _layout_face_maps(layout)

    neutral = [_frame("neutral", accel=(0.0, 0.0, 1.0), gyro=(0.0, 0.0, 0.0))]
    buttons = [
        _frame("button A", btn2=bits["A"]),
        _frame("button B", btn2=bits["B"]),
        _frame("button X", btn2=bits["X"]),
        _frame("button Y", btn2=bits["Y"]),
        _frame("shoulders R1+L1", btn2=0x08 | 0x04),
        _frame("menu buttons", btn1=0xFF, home=1),
        _frame(
            "analog fallback A",
            analog_face=_with_analog_face(analog_index["A"]),
        ),
        _frame("buttons released"),
    ]
    dpad = [
        _frame("dpad left", btn1=0x80),
        _frame("dpad down", btn1=0x40),
        _frame("dpad right", btn1=0x20),
        _frame("dpad up", btn1=0x10),
        _frame("dpad left+down", btn1=0x80 | 0x40),
        _frame("dpad analog fallback", analog_dpad=(255, 255, 0, 0)),
        _frame("dpad released"),
    ]
    sticks = [
        _frame("left up-right, right down-left", lx=255, ly=255, rx=0, ry=0),
        _frame("left down-left, right up-right", lx=0, ly=0, rx=255, ry=255),
        _frame("left full up, right centered", lx=128, ly=255, rx=128, ry=128),
        _frame(
            "left full down, right full right", lx=128, ly=0, rx=255, ry=128
        ),
        _frame("sticks centered"),
    ]
    triggers = [
        _frame("analog triggers", analog_l2=80, analog_r2=160),
        _frame("L2 full, R2 released", analog_l2=255, analog_r2=0),
        _frame(
            "digital trigger fallback",
            btn2=0x01 | 0x02,
            analog_l2=0,
            analog_r2=0,
        ),
        _frame("triggers released"),
    ]
    motion = [
        _frame("motion flat 1g", accel=(0.0, 0.0, 1.0), gyro=(0.0, 0.0, 0.0)),
        _frame(
            "motion tilt +X", accel=(1.0, 0.0, 0.0), gyro=(90.0, 0.0, 0.0)
        ),
        _frame(
            "motion tilt -Y", accel=(0.0, -1.0, 0.0), gyro=(0.0, -90.0, 0.0)
        ),
        _frame(
            "motion inverted Z", accel=(0.0, 0.0, -1.0), gyro=(0.0, 0.0, 180.0)
        ),
        _frame("motion level"),
    ]
    disconnect = [
        _frame("connected neutral"),
        _frame("disconnected", duration=1.0, state=0, active=0),
        _frame("connected again"),
        _frame(
            "inactive with motion",
            duration=1.0,
            state=0,
            active=0,
            gyro=(30.0, 0.0, 0.0),
        ),
        _frame("reconnected neutral"),
    ]
    malformed = _malformed_frames()

    if scenario == "neutral":
        return neutral
    if scenario == "buttons":
        return neutral + buttons
    if scenario == "dpad":
        return neutral + dpad
    if scenario == "sticks":
        return neutral + sticks
    if scenario == "triggers":
        return neutral + triggers
    if scenario == "motion":
        return neutral + motion
    if scenario == "disconnect":
        return disconnect
    if scenario == "malformed":
        return malformed
    if scenario == "all":
        return (
            neutral
            + buttons
            + dpad
            + sticks
            + triggers
            + motion
            + disconnect
            + malformed
        )
    raise ValueError(f"unknown scenario: {scenario}")


def _packet_for_frame(frame: Frame, counter: int, slot: int) -> bytes:
    if "_raw" in frame.kwargs:
        return frame.kwargs["_raw"]
    kwargs = dict(frame.kwargs)
    kwargs.setdefault("slot", slot)
    kwargs["counter"] = counter
    return build_pad_data(**kwargs)


def run_sender(args: argparse.Namespace) -> int:
    frames = scenario_frames(args.scenario, args.face_layout)
    if not frames or sum(frame.duration for frame in frames) <= 0:
        print("error: empty scenario", file=sys.stderr)
        return 2
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dest = (socket.gethostbyname(args.host), args.port)
    start = time.monotonic()
    end = start + args.duration if args.duration > 0 else float("inf")
    interval = 1.0 / args.rate
    frame_index = 0
    frame_deadline = start + frames[0].duration
    next_send = start
    counter = 1
    last_label = None

    print(
        f"[send] {args.host}:{args.port} scenario={args.scenario} "
        f"layout={args.face_layout} rate={args.rate:g}Hz "
        f"duration={args.duration:g}s",
        flush=True,
    )
    try:
        while time.monotonic() < end:
            now = time.monotonic()
            if now >= frame_deadline:
                frame_index = (frame_index + 1) % len(frames)
                frame_deadline = now + frames[frame_index].duration
            frame = frames[frame_index]
            packet = _packet_for_frame(frame, counter, args.slot)
            sock.sendto(packet, dest)
            if frame.label != last_label:
                print(
                    f"[send] frame={frame.label!r} seq={counter} len={len(packet)}",
                    flush=True,
                )
                last_label = frame.label
            counter += 1
            next_send += interval
            delay = next_send - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            else:
                next_send = time.monotonic()
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
    return 0


def run_server(args: argparse.Namespace) -> int:
    frames = scenario_frames(args.scenario, args.face_layout)
    if not frames:
        print("error: empty scenario", file=sys.stderr)
        return 2
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", args.port))
    sock.setblocking(False)
    server_uid = int.from_bytes(os.urandom(4), "little") or DEFAULT_UID
    clients: dict[tuple[str, int], int] = {}
    frame_index = 0
    frame_deadline = time.monotonic() + frames[0].duration
    next_send = time.monotonic()
    interval = 1.0 / args.rate
    counter = 1
    start = time.monotonic()
    end = start + args.duration if args.duration > 0 else float("inf")

    print(
        f"[serve] listening on 0.0.0.0:{args.port} scenario={args.scenario} "
        f"layout={args.face_layout} rate={args.rate:g}Hz",
        flush=True,
    )
    try:
        while time.monotonic() < end:
            now = time.monotonic()
            timeout = 0.05
            if clients and next_send > now:
                timeout = min(timeout, max(0.0, next_send - now))
            readable, _, _ = select.select([sock], [], [], timeout)
            if readable:
                while True:
                    try:
                        datagram, addr = sock.recvfrom(4096)
                    except BlockingIOError:
                        break
                    _handle_server_request(
                        args, sock, server_uid, clients, frames, datagram, addr
                    )

            now = time.monotonic()
            if now >= frame_deadline:
                frame_index = (frame_index + 1) % len(frames)
                frame_deadline = now + frames[frame_index].duration
            if clients and now >= next_send:
                frame = frames[frame_index]
                for client_addr, slot in list(clients.items()):
                    packet = _packet_for_frame(frame, counter, slot)
                    sock.sendto(packet, client_addr)
                counter += 1
                next_send = max(next_send + interval, now)
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
    return 0


def _handle_server_request(
    args: argparse.Namespace,
    sock: socket.socket,
    server_uid: int,
    clients: dict[tuple[str, int], int],
    frames: list[Frame],
    datagram: bytes,
    addr: tuple[str, int],
) -> None:
    try:
        packet = parse_packet(datagram)
    except ValueError as exc:
        print(f"[serve] invalid packet from {addr[0]}:{addr[1]}: {exc}", flush=True)
        return
    if packet.magic != MAGIC_CLIENT:
        print(
            f"[serve] ignored non-client magic {packet.magic!r} "
            f"from {addr[0]}:{addr[1]}",
            flush=True,
        )
        return
    if packet.version > PROTOCOL_VERSION:
        print(
            f"[serve] ignored unsupported version {packet.version} "
            f"from {addr[0]}:{addr[1]}",
            flush=True,
        )
        return

    data = packet.data
    if packet.msg_type == TYPE_VERSION:
        print(f"[serve] version request from {addr[0]}:{addr[1]}", flush=True)
        sock.sendto(build_version_response(uid=server_uid), addr)
    elif packet.msg_type == TYPE_LIST_PORTS:
        if len(data) < 24:
            print("[serve] short ListPorts request", flush=True)
            return
        count = struct.unpack_from("<I", data, 20)[0]
        if count > 4 or len(data) < 24 + count:
            print(f"[serve] invalid ListPorts count={count}", flush=True)
            return
        slots = list(data[24 : 24 + count])
        print(f"[serve] list ports {slots} from {addr[0]}:{addr[1]}", flush=True)
        for slot in slots:
            sock.sendto(build_port_info(uid=server_uid, slot=slot), addr)
    elif packet.msg_type == TYPE_PAD_DATA:
        if len(data) < 28:
            print("[serve] short PadDataRequest", flush=True)
            return
        flags = data[20]
        slot = data[21] if (flags & 0x01) else 0
        if slot > 3:
            slot = 0
        clients[addr] = slot
        print(
            f"[serve] registered {addr[0]}:{addr[1]} slot={slot} flags={flags}",
            flush=True,
        )
        frame = frames[0]
        sock.sendto(_packet_for_frame(frame, 0, slot), addr)
    else:
        print(
            f"[serve] ignored message type 0x{packet.msg_type:08x} "
            f"from {addr[0]}:{addr[1]}",
            flush=True,
        )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Send synthetic DSU/Cemuhook packets or run a mock DSU server."
    )
    parser.add_argument("--host", default="127.0.0.1", help="target host in sender mode")
    parser.add_argument(
        "--port",
        type=int,
        default=None,
        help=(
            f"target port in sender mode (default {DEFAULT_PORT}); "
            f"bind port in --serve mode (default {DEFAULT_SERVE_PORT})"
        ),
    )
    parser.add_argument(
        "--serve",
        action="store_true",
        help="run as a mock DSU server and wait for requests",
    )
    parser.add_argument(
        "--scenario",
        choices=[
            "neutral",
            "buttons",
            "dpad",
            "sticks",
            "triggers",
            "motion",
            "disconnect",
            "malformed",
            "all",
        ],
        default="neutral",
        help="packet sequence to send",
    )
    parser.add_argument(
        "--face-layout",
        choices=["ds4", "canonical"],
        default="ds4",
        help="face button semantic layout used by generated button scenarios",
    )
    parser.add_argument("--slot", type=int, default=0, choices=[0, 1, 2, 3])
    parser.add_argument(
        "--rate", type=float, default=30.0, help="packets per second (default 30)"
    )
    parser.add_argument(
        "--duration",
        type=float,
        default=None,
        help="seconds to run; 0 means forever (sender default 5, serve default forever)",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.rate <= 0:
        parser.error("--rate must be positive")
    if args.port is None:
        args.port = DEFAULT_SERVE_PORT if args.serve else DEFAULT_PORT
    if not (1 <= args.port <= 65535):
        parser.error("--port must be in 1..65535")
    if args.duration is None:
        args.duration = 0.0 if args.serve else 5.0
    if args.duration < 0:
        parser.error("--duration must be >= 0")
    if args.serve:
        return run_server(args)
    return run_sender(args)


if __name__ == "__main__":
    sys.exit(main())
