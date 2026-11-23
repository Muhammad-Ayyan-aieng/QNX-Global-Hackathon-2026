#!/usr/bin/env python3
"""
M2 fail-safe scenarios against Interlock RT on QNX 8.0.

Usage:
    python3 host/fault_demo.py <qnx-ip>

Requires a fresh start of the Interlock processes (scripts/deploy.sh does that)
and SSH key access to root@<qnx-ip> (used to kill and restart the validator).

Scenarios
  F1  safe by default: after start-up, moves and RESET are refused until
      heartbeats arrive
  F2  heartbeats + RESET -> NORMAL
  F3  stale command (sent 300 ms "ago") is rejected
  F4  a second move while the first is executing is rejected (BUSY)
  F5  AI heartbeat lost in the middle of a move -> robot brakes -> SAFE_STOP;
      moves and RESET refused until heartbeats return
  F6  validator process killed in the middle of a move -> controller brakes,
      gateway fails closed; recovery after restart + RESET
  F7  (protocol v3) a second program - e.g. a forgotten Studio window - cannot
      command, reset or keep the robot alive while the planner owns it
"""
import argparse
import subprocess
import sys
import time

from interlock_proto import Heartbeat, Session, now_us

results = []


def check(name, cond, detail=""):
    results.append((name, bool(cond)))
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}{'  - ' + detail if detail else ''}")


def show(label, r):
    if r is None:
        print(f"    {label}: TIMEOUT")
    else:
        print(f"    {label}: {r.verdict:<19} mode={r.mode:<9} fault={r.fault}")
    return r


def verdict(r):
    return r.verdict if r else "TIMEOUT"


def ssh(host, command, timeout=10):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", "-n", f"root@{host}", command],
                          capture_output=True, text=True, timeout=timeout)


def watch_modes(s, seconds, period=0.005):
    """Poll STATUS; return [(t_host, mode, fault, speed)] whenever mode changes."""
    changes, last, t_end = [], None, time.monotonic() + seconds
    while time.monotonic() < t_end:
        r = s.status()
        if r is not None and r.mode != last:
            changes.append((time.monotonic(), r.mode, r.fault, r.measured))
            last = r.mode
        time.sleep(period)
    return changes


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=5555)
    args = ap.parse_args()
    host = args.host

    s = Session(host, args.port)
    hb = Heartbeat(host, args.port)
    hb.bind(s)                                        # protocol v3: one planner session

    print("F1  safe by default (no heartbeat yet)")
    r = show("move", s.move(0.0, 0.2, 0.3, 1000))
    check("move refused at start-up (no planner session yet)", verdict(r) == "REJECT_SESSION")
    r = show("reset", s.reset())
    check("reset refused without heartbeat", verdict(r) == "REJECT_SAFE_STATE")

    print("\nF2  heartbeats + reset")
    hb.start()
    time.sleep(0.3)
    r = show("reset", s.reset())
    check("reset accepted once healthy", verdict(r) == "ACCEPT" and r.mode == "NORMAL")
    check("reset opened a planner session", s.session_id != 0)

    print("\nF3  stale command")
    r = show("move sent 300 ms ago", s.move(0.0, 0.1, 0.3, 1000, sent_us=now_us() - 300_000))
    check("stale command rejected", verdict(r) == "REJECT_STALE",
          f"{r.measured:.1f} ms late, limit {r.limit:.0f} ms" if r else "")

    print("\nF4  busy")
    r1 = show("move A (2 s)", s.move(0.0, 0.3, 0.3, 2000))
    r2 = show("move B while A runs", s.move(0.0, 0.0, 0.3, 2000))
    check("first move accepted", verdict(r1) == "ACCEPT")
    check("second move rejected while busy", verdict(r2) == "REJECT_BUSY")
    time.sleep(2.2)

    print("\nF5  AI heartbeat lost mid-move")
    r = show("move (0.0,0.3)->(0.0,-0.3) over 3 s", s.move(0.0, -0.3, 0.3, 3000))
    check("long move accepted", verdict(r) == "ACCEPT")
    time.sleep(1.2)                                   # near peak speed
    t_last_hb = hb.stop()
    changes = watch_modes(s, 1.5)
    for t, mode, fault, speed in changes:
        print(f"    +{(t - t_last_hb) * 1000:7.1f} ms after last heartbeat: mode={mode:<9} fault={fault:<15} speed={speed:.3f} m/s")
    modes = [c[1] for c in changes]
    check("robot braked", "BRAKING" in modes)
    check("robot reached SAFE_STOP", modes[-1:] == ["SAFE_STOP"] if modes else False)
    braking = [c for c in changes if c[1] == "BRAKING"]
    if braking:
        dt = (braking[0][0] - t_last_hb) * 1000
        check("braking began within heartbeat timeout + 100 ms", dt < 300, f"{dt:.0f} ms (timeout 200 ms)")
    r = show("move while stopped", s.move(0.0, 0.0, 0.3, 2000))
    check("move refused: the safe stop ended the session", verdict(r) == "REJECT_SESSION")
    r = show("reset without heartbeat", s.reset())
    check("reset refused while AI silent", verdict(r) == "REJECT_SAFE_STATE")
    hb.start()
    time.sleep(0.3)
    r = show("reset with heartbeat", s.reset())
    check("reset accepted after recovery", verdict(r) == "ACCEPT")

    print("\nF6  validator killed mid-move")
    r = show("move over 3 s", s.move(0.0, 0.3, 0.3, 3000))
    check("move accepted", verdict(r) == "ACCEPT")
    time.sleep(1.2)
    t_kill = time.monotonic()
    ssh(host, "slay -f interlock_validator")
    print(f"    validator killed ({(time.monotonic() - t_kill) * 1000:.0f} ms ssh round trip)")
    r = show("move after kill", s.move(0.0, 0.0, 0.3, 2000))
    check("gateway fails closed", verdict(r) == "REJECT_UNAVAILABLE")
    time.sleep(1.0)
    log = ssh(host, "tail -4 /data/interlock/controller.log").stdout
    print("    controller log:\n" + "".join(f"      {l}\n" for l in log.splitlines()))
    check("controller braked on VALIDATOR_DOWN", "VALIDATOR_DOWN" in log and "BRAKING" in log)
    check("controller reached SAFE_STOP", "SAFE_STOP" in log)

    # restart the validator and recover
    subprocess.run(["timeout", "5", "ssh", "-o", "BatchMode=yes", "-n", f"root@{host}",
                    "cd /data/interlock && ./interlock_validator >> validator.log 2>&1 < /dev/null & sleep 1"],
                   capture_output=True)
    time.sleep(0.5)
    r = show("reset after validator restart", s.reset())
    check("recovered after validator restart", verdict(r) == "ACCEPT" and r.mode == "NORMAL")

    print("\nF7  a stranger cannot keep the robot alive or take it over")
    stranger = Session(host, args.port)                # e.g. a forgotten Studio window
    stranger_hb = Heartbeat(host, args.port)
    stranger_hb.bind(stranger)
    r = show("stranger: move", stranger.move(0.0, 0.1, 0.3, 2000))
    check("stranger's command refused", verdict(r) == "REJECT_SESSION")
    r = show("stranger: reset", stranger.reset())
    check("stranger's RESET refused while the planner owns the robot", verdict(r) == "REJECT_SESSION")
    stranger_hb.start()
    time.sleep(0.3)
    check("stranger's heartbeats refused", stranger_hb.sent > 0 and stranger_hb.acked == 0,
          f"{stranger_hb.acked}/{stranger_hb.sent} acknowledged")
    hb.stop()                                         # the real planner goes silent...
    f_stop = watch_modes(s, 1.0)
    modes = [c[1] for c in f_stop]
    check("robot stops although the stranger keeps sending heartbeats", "SAFE_STOP" in modes,
          " -> ".join(modes))
    stranger_hb.stop()
    passed = sum(ok for _, ok in results)
    print(f"\n{passed}/{len(results)} checks passed")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
