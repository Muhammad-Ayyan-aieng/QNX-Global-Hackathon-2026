#!/usr/bin/env python3
"""
M7 end-to-end checks: a person enters the robot cell (speed and separation
monitoring), on the QNX target, over the real protocol.

Usage:
    python3 host/m7_check.py <qnx-ip> [--trials 10]

Stop Interlock Studio first: its simulated sensor reports "area clear" 20 times
a second and would overwrite this script's reports.

Checks
  P1  the sensor is heard without a planner session (robot stopped, no owner)
      and QNX telemetry shows the person where the sensor put them
  P2  bad sensor reports are refused: replayed, corrupted, 300 ms late, impossible
  P3  moves are judged against the person at their own peak speed: the same path
      is accepted slowly and refused fast (REJECT_PERSON); into the person: refused
  P4  no false stops: a slow move past a standing person runs to the end
  P5  a person steps in front of a full-speed move (repeated --trials times):
      the QNX controller brakes on its own (fault PERSON_IN_PATH), the robot
      stops, and in EVERY telemetry frame after the person appeared the robot
      kept at least the 0.10 m clearance
  P6  recovery: RESET works, moves near the person stay refused, and after the
      person leaves the same move is accepted
  P7  the sensor can only add protection: with the area reported clear, the
      fixed operator zone is still enforced
  P8  cat /dev/interlock shows the person and the separation distance
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
import threading
import time

from interlock_proto import (Heartbeat, Link, PresenceSensor, Session, TelemetryClient,
                             now_us, pack_presence)

RESULTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results")
CLEARANCE = 0.10
results = []


def check(name, cond, detail=""):
    results.append((name, bool(cond)))
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}{'  - ' + detail if detail else ''}")


def gap(p, z):
    """Horizontal distance from point p to footprint z = (x0, y0, x1, y1)."""
    dx = max(z[0] - p[0], 0.0, p[0] - z[2])
    dy = max(z[1] - p[1], 0.0, p[1] - z[3])
    return (dx * dx + dy * dy) ** 0.5


class Rig:
    def __init__(self, host):
        self.host = host
        self.frames = []
        self.lock = threading.Lock()
        self.tel = TelemetryClient(host, on_frame=self._frame)
        self.tel.start()
        self.session = Session(host)
        self.hb = Heartbeat(host)
        self.hb.bind(self.session)
        self.sensor = PresenceSensor(host)      # reports on demand here (no 20 Hz loop)

    def _frame(self, f):
        with self.lock:
            self.frames.append(f)

    def report(self, zone):
        self.sensor.set(zone)
        return self.sensor.report_once()

    def ready(self):
        self.hb.start()
        time.sleep(0.3)
        f = self.tel.wait_for(lambda f: True, 2.0)
        if f and f.mode == "NORMAL" and self.session.session_id:
            return True
        r = self.session.reset()
        return bool(r and r.verdict == "ACCEPT")

    def move(self, target, ms, wait=True):
        r = self.session.move(*target, ms)
        if r and r.verdict == "ACCEPT" and wait:
            t = time.monotonic()
            self.tel.wait_for(lambda f: f.received > t + 0.05 and not f.moving, ms / 1000 + 3)
        return r


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--trials", type=int, default=10)
    args = ap.parse_args()
    rig = Rig(args.host)
    if rig.tel.wait_for(lambda f: True, 3.0) is None:
        print("no telemetry from QNX")
        return 1
    person = (-0.40, 0.20, -0.30, 0.30)

    print("P1  sensor heard without a planner session; telemetry shows the person")
    rig.report(None)
    r = rig.report(person)
    check("PRESENCE_ACK with no planner session", r and r.verdict == "PRESENCE_ACK", r.verdict if r else "TIMEOUT")
    t = time.monotonic()
    f = rig.tel.wait_for(lambda f: f.received > t and f.person is not None, 1.0)
    check("QNX telemetry reports the person", f is not None and all(abs(a - b) < 1e-4 for a, b in zip(f.person, person)),
          str(f.person if f else None))

    print("P2  bad sensor reports are refused")
    link = Link(args.host)
    seq = rig.sensor.seq
    replay = link.request(pack_presence(seq, True, person))
    check("replayed report -> REJECT_SEQUENCE", replay and replay.verdict == "REJECT_SEQUENCE", replay.verdict if replay else "")
    bad = bytearray(pack_presence(seq + 10, True, person))
    bad[20] ^= 0x40
    r = link.request(bytes(bad))
    check("corrupted report -> REJECT_CRC", r and r.verdict == "REJECT_CRC", r.verdict if r else "")
    rig.report(person)                                     # fresh reference sample
    late = link.request(pack_presence(rig.sensor.seq + 20, True, person, sent_us=now_us() - 300_000))
    check("300 ms late report -> REJECT_STALE", late and late.verdict == "REJECT_STALE", late.verdict if late else "")
    rig.sensor.seq += 20
    imp = link.request(pack_presence(rig.sensor.seq + 1, True, (0.3, 0.2, 0.1, 0.4)))
    check("empty zone (min > max) -> REJECT_MALFORMED", imp and imp.verdict == "REJECT_MALFORMED", imp.verdict if imp else "")
    rig.sensor.seq += 1

    print("P3  moves judged at their own peak speed")
    check("planner session ready", rig.ready())
    rig.report(person)
    r = rig.move((0.0, 0.0, 0.3), 3000)
    fast = rig.move((-0.15, 0.25, 0.3), 1200, wait=False)
    check("fast move ending 0.15 m from the person -> REJECT_PERSON", fast and fast.verdict == "REJECT_PERSON",
          f"{fast.verdict} (needs {fast.measured:.3f} m)" if fast else "")
    into = rig.move((-0.35, 0.25, 0.3), 4000, wait=False)
    check("move into the person -> REJECT_PERSON", into and into.verdict == "REJECT_PERSON", into.verdict if into else "")

    print("P4  no false stops: slow move past the standing person")
    slow = rig.move((-0.15, 0.25, 0.3), 3000)
    f = rig.tel.latest
    check("slow move on the same path accepted", slow and slow.verdict == "ACCEPT",
          f"{slow.verdict} (needs {slow.measured:.3f} m)" if slow else "")
    check("...and it ran to the end, robot still NORMAL", f.mode == "NORMAL" and abs(f.position[0] + 0.15) < 1e-3,
          f"{f.mode} at {tuple(round(v, 3) for v in f.position)}")
    rig.move((0.0, 0.0, 0.3), 3000)

    print(f"P5  a person steps in front of a full-speed move ({args.trials} trials)")
    walker = (0.30, -0.45, 0.40, -0.25)
    start, goal = (-0.45, -0.35, 0.3), (0.45, -0.35, 0.3)
    trials = []
    for i in range(args.trials):
        rig.report(None)
        if not rig.ready():
            check(f"trial {i + 1}: ready", False)
            continue
        rig.move(start, 3000)
        with rig.lock:
            rig.frames.clear()
        r = rig.move(goal, 3700, wait=False)          # peak 0.49 m/s, just under the limit
        if not (r and r.verdict == "ACCEPT"):
            check(f"trial {i + 1}: full-speed move accepted", False, r.verdict if r else "")
            continue
        rig.tel.wait_for(lambda f: f.position[0] >= 0.0, 4.0)
        rep = rig.report(walker)
        t_seen = time.monotonic()
        brake = rig.tel.wait_for(lambda f: f.received > t_seen and f.fault == "PERSON_IN_PATH", 2.0)
        stop = rig.tel.wait_for(lambda f: f.received > t_seen and f.mode == "SAFE_STOP", 3.0)
        with rig.lock:
            after = [f for f in rig.frames if f.received >= t_seen]
        min_gap = min(gap(f.position, walker) for f in after) if after else float("nan")
        trials.append({
            "report": rep.verdict if rep else "TIMEOUT",
            "speed_at_brake": round(brake.speed, 3) if brake else None,
            "detect_ms": round((brake.received - t_seen) * 1000, 1) if brake else None,
            "stop_gap_m": round(gap(stop.position, walker), 3) if stop else None,
            "min_gap_m": round(min_gap, 3), "frames": len(after),
        })
        print(f"    trial {i + 1}: {trials[-1]}")
        rig.report(None)
    ok = [t for t in trials if t["detect_ms"] is not None and t["stop_gap_m"] is not None]
    check("every trial: QNX braked on its own (PERSON_IN_PATH) and stopped", len(ok) == args.trials,
          f"{len(ok)}/{args.trials}")
    if ok:
        gaps = [t["min_gap_m"] for t in ok]
        check(f"every telemetry frame kept >= {CLEARANCE:.2f} m from the person", min(gaps) >= CLEARANCE,
              f"closest {min(gaps):.3f} m over {sum(t['frames'] for t in ok)} frames")
        det = [t["detect_ms"] for t in ok]
        print(f"    braking seen in telemetry {min(det):.0f}-{max(det):.0f} ms after the report "
              f"(median {statistics.median(det):.0f} ms; includes the 20 ms telemetry period); "
              f"stopped {min(t['stop_gap_m'] for t in ok):.3f}-{max(t['stop_gap_m'] for t in ok):.3f} m away")

    print("P6  recovery")
    rig.report(person)
    check("RESET after the protective stop", rig.ready())
    rig.move((0.0, 0.0, 0.3), 3000)
    near = rig.move((-0.35, 0.25, 0.3), 4000, wait=False)
    check("person still there: move into them refused", near and near.verdict == "REJECT_PERSON", near.verdict if near else "")
    rig.report(None)
    back = rig.move((-0.15, 0.25, 0.3), 1200)
    check("person left: the fast move is accepted", back and back.verdict == "ACCEPT", back.verdict if back else "")
    rig.move((0.0, 0.0, 0.3), 3000)

    print("P7  the sensor can only add protection")
    rig.report(None)
    ko = rig.move((0.30, 0.0, 0.3), 3000, wait=False)
    check("area clear, fixed operator zone still enforced", ko and ko.verdict == "REJECT_KEEPOUT", ko.verdict if ko else "")

    print("P8  /dev/interlock")
    rig.report(person)
    out = subprocess.run(["ssh", "-o", "BatchMode=yes", "-n", f"root@{args.host}", "cat /dev/interlock"],
                         capture_output=True, text=True, timeout=20).stdout
    line = next((l for l in out.splitlines() if "person" in l), "")
    check("person line in /dev/interlock", "x -0.40..-0.30" in line, line.strip())
    rig.report(None)
    rig.hb.stop()

    os.makedirs(RESULTS, exist_ok=True)
    with open(os.path.join(RESULTS, "m7_person.json"), "w") as fh:
        json.dump({"date": time.strftime("%Y-%m-%d"), "trials": trials,
                   "clearance_m": CLEARANCE}, fh, indent=1)
    passed = sum(ok for _, ok in results)
    print(f"\n{passed}/{len(results)} checks passed")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
