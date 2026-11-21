#!/usr/bin/env python3
"""
Milestone 1 host client: sends a scripted set of proposed moves to the QNX
Interlock gateway over UDP and prints each decision.

Usage:
    python3 host/interlock_client.py <qnx-ip> [--port 5555]

The scenario sequence matches qnx/tests/test_rules.c, so the expected verdicts
are known in advance and the script reports PASS/FAIL for each.
"""
import argparse
import math
import socket
import struct
import sys
import zlib

MAGIC = 0x4B434C49
VERSION = 1
MSG_COMMAND = 1

CMD_FMT = "<IHHI3fII"     # interlock_cmd_wire_t   (32 bytes)
REPLY_FMT = "<IHHIffII"   # interlock_reply_wire_t (28 bytes)

VERDICTS = [
    "ACCEPT", "REJECT_MALFORMED", "REJECT_CRC", "REJECT_SEQUENCE",
    "REJECT_DURATION", "REJECT_WORKSPACE", "REJECT_KEEPOUT",
    "REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_UNAVAILABLE",
]


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def make_cmd(seq, x, y, z, duration_ms, corrupt_crc=False, truncate=0) -> bytes:
    body = struct.pack(CMD_FMT[:-1], MAGIC, VERSION, MSG_COMMAND, seq, x, y, z, duration_ms)
    crc = crc32(body) ^ (1 if corrupt_crc else 0)
    pkt = body + struct.pack("<I", crc)
    return pkt[:-truncate] if truncate else pkt


# (description, packet, expected verdict)
SCENARIOS = [
    ("valid move",                    make_cmd(1, 0.10, 0.10, 0.30, 1000),       "ACCEPT"),
    ("too fast (0.4 m in 0.5 s)",     make_cmd(2, -0.30, 0.10, 0.30, 500),       "REJECT_VELOCITY"),
    ("too abrupt (0.02 m in 0.1 s)",  make_cmd(3, 0.12, 0.10, 0.30, 100),        "REJECT_ACCEL"),
    ("outside workspace",             make_cmd(4, 0.90, 0.10, 0.30, 3000),       "REJECT_WORKSPACE"),
    ("reposition",                    make_cmd(5, 0.10, -0.30, 0.30, 2000),      "ACCEPT"),
    ("reposition",                    make_cmd(6, 0.35, -0.30, 0.30, 1500),      "ACCEPT"),
    ("path crosses operator zone",    make_cmd(7, 0.35, 0.30, 0.30, 3000),       "REJECT_KEEPOUT"),
    ("corrupted in transit",          make_cmd(8, 0.0, 0.0, 0.30, 2500, corrupt_crc=True), "REJECT_CRC"),
    ("NaN coordinate",                make_cmd(9, math.nan, 0.0, 0.30, 2500),    "REJECT_MALFORMED"),
    ("replay of seq 6",               make_cmd(6, 0.35, -0.30, 0.30, 1500),      "REJECT_SEQUENCE"),
    ("truncated packet",              make_cmd(10, 0.0, 0.0, 0.30, 2500, truncate=4), "REJECT_MALFORMED"),
    ("zero duration",                 make_cmd(11, 0.0, 0.0, 0.30, 0),           "REJECT_DURATION"),
    ("return home",                   make_cmd(12, 0.0, 0.0, 0.30, 2500),        "ACCEPT"),
]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="IP address of the QNX target running interlock_gateway")
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--timeout", type=float, default=1.0)
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(args.timeout)
    passed = 0

    print(f"{'#':>2}  {'scenario':<30} {'verdict':<18} {'measured':>9} {'limit':>8} {'qnx ns':>8}  result")
    for i, (desc, pkt, expected) in enumerate(SCENARIOS, 1):
        sock.sendto(pkt, (args.host, args.port))
        try:
            data, _ = sock.recvfrom(64)
        except socket.timeout:
            print(f"{i:>2}  {desc:<30} {'TIMEOUT':<18} {'':>9} {'':>8} {'':>8}  FAIL")
            continue

        if len(data) != struct.calcsize(REPLY_FMT):
            print(f"{i:>2}  {desc:<30} bad reply length {len(data)}  FAIL")
            continue
        magic, _ver, verdict, _seq, measured, limit, ns, crc = struct.unpack(REPLY_FMT, data)
        if magic != MAGIC or crc != crc32(data[:-4]):
            print(f"{i:>2}  {desc:<30} reply failed integrity check  FAIL")
            continue

        name = VERDICTS[verdict] if verdict < len(VERDICTS) else f"UNKNOWN({verdict})"
        ok = name == expected
        passed += ok
        print(f"{i:>2}  {desc:<30} {name:<18} {measured:>9.3f} {limit:>8.3f} {ns:>8}  "
              f"{'PASS' if ok else 'FAIL (expected ' + expected + ')'}")

    print(f"\n{passed}/{len(SCENARIOS)} scenarios behaved as expected")
    return 0 if passed == len(SCENARIOS) else 1


if __name__ == "__main__":
    sys.exit(main())
