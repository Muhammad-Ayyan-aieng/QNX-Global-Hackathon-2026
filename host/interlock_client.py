#!/usr/bin/env python3
"""
Rule scenarios: sends a scripted set of proposed moves to Interlock RT on QNX
and checks every decision.

Usage:
    python3 host/interlock_client.py <qnx-ip> [--port 5555]

Since M2 the robot is safe by default: the client first starts planner
heartbeats and sends RESET, and it waits for each accepted move to finish
(the QNX controller executes it in real time) before sending the next one.
The expected verdicts match qnx/tests/test_rules.c.
"""
import argparse
import math
import sys
import time

from interlock_proto import Heartbeat, Session, pack_cmd

# (description, kind, args, expected verdict)
#   kind "move": Session.move(*args); "raw": send a hand-made packet
SCENARIOS = [
    ("valid move",                   "move", (0.10, 0.10, 0.30, 1000),  "ACCEPT"),
    ("too fast (0.4 m in 0.5 s)",    "move", (-0.30, 0.10, 0.30, 500),  "REJECT_VELOCITY"),
    ("too abrupt (0.02 m in 0.1 s)", "move", (0.12, 0.10, 0.30, 100),   "REJECT_ACCEL"),
    ("outside workspace",            "move", (0.90, 0.10, 0.30, 3000),  "REJECT_WORKSPACE"),
    ("reposition",                   "move", (0.10, -0.30, 0.30, 2000), "ACCEPT"),
    ("reposition",                   "move", (0.35, -0.30, 0.30, 1500), "ACCEPT"),
    ("path crosses operator zone",   "move", (0.35, 0.30, 0.30, 3000),  "REJECT_KEEPOUT"),
    ("corrupted in transit",         "raw",  ("crc",),                  "REJECT_CRC"),
    ("NaN coordinate",               "move", (math.nan, 0.0, 0.30, 2500), "REJECT_MALFORMED"),
    ("replay of an earlier command", "raw",  ("replay",),               "REJECT_SEQUENCE"),
    ("truncated packet",             "raw",  ("short",),                "REJECT_MALFORMED"),
    ("zero duration",                "move", (0.0, 0.0, 0.30, 0),       "REJECT_DURATION"),
    ("return home",                  "move", (0.0, 0.0, 0.30, 2500),    "ACCEPT"),
]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="IP address of the QNX target running interlock_gateway")
    ap.add_argument("--port", type=int, default=5555)
    args = ap.parse_args()

    hb = Heartbeat(args.host, args.port)
    s = Session(args.host, args.port)
    hb.bind(s)                            # protocol v3: heartbeats carry our session ID

    hb.start()
    time.sleep(0.3)                       # let the watchdog see fresh heartbeats
    r = s.reset()
    print(f"reset: {r.verdict if r else 'TIMEOUT'}  mode={r.mode if r else '?'}  "
          f"session {'opened' if s.session_id else 'NOT opened'}")
    if not r or r.verdict != "ACCEPT":
        print("could not leave the safe state; is everything running?")
        hb.stop()
        return 1

    replay_pkt = None
    passed = 0
    print(f"\n{'#':>2}  {'scenario':<30} {'verdict':<18} {'measured':>9} {'limit':>8} {'qnx ns':>7}  {'mode':<9} result")
    for i, (desc, kind, a, expected) in enumerate(SCENARIOS, 1):
        if kind == "move":
            seq = s.next_seq()
            pkt = pack_cmd(seq, *a, session=s.session_id)
            if i == 6:
                replay_pkt = pkt            # remembered for the replay scenario
            r = s.link.request(pkt)
        elif a[0] == "crc":
            r = s.link.request(pack_cmd(s.next_seq(), 0.0, 0.0, 0.30, 2500, corrupt_crc=True,
                                        session=s.session_id))
        elif a[0] == "replay":
            r = s.link.request(replay_pkt)
        else:  # short
            r = s.link.request(pack_cmd(s.next_seq(), 0.0, 0.0, 0.30, 2500, truncate=4,
                                        session=s.session_id))

        if r is None:
            print(f"{i:>2}  {desc:<30} {'TIMEOUT':<18}  FAIL")
            continue
        ok = r.verdict == expected
        passed += ok
        print(f"{i:>2}  {desc:<30} {r.verdict:<18} {r.measured:>9.3f} {r.limit:>8.3f} {r.validate_ns:>7}  "
              f"{r.mode:<9} {'PASS' if ok else 'FAIL (expected ' + expected + ')'}")

        if r.verdict == "ACCEPT" and kind == "move":
            # Let the controller finish the move. The QNX VM's clock was measured up
            # to 9 % off the host's (M2), so allow 15 % + 0.2 s rather than an exact wait.
            time.sleep(a[3] / 1000.0 * 1.15 + 0.2)

    hb.stop()
    print(f"\n{passed}/{len(SCENARIOS)} scenarios behaved as expected")
    return 0 if passed == len(SCENARIOS) else 1


if __name__ == "__main__":
    sys.exit(main())
