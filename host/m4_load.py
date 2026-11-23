#!/usr/bin/env python3
"""
M4 load experiment: what does a CPU hog at each QNX priority do to Interlock?

    python3 host/m4_load.py <qnx-ip> [--levels none,10,25,35,45,55,65] [--seconds 8]

For each level the robot shuttles between two safe points while
`interlock_load` burns both vCPUs of the QNX VM at that SCHED_FIFO priority.
Measured per level:
  - control loop (from the controller itself, via interlock_ctl): mean, max,
    late periods (> 1.25 ms), overruns (> 1.5 ms)
  - command round trips from the host: median, max, timeouts
  - heartbeats acknowledged vs sent
  - the robot's mode and fault afterwards (did it fail safe?)
Results are printed as a table and saved to results/m4_load.csv and .md.

Reference priorities on the target: watchdog 60, controller 50, validator 40,
gateway 30, io-sock network threads 21 (some 10/30), telemetry 20, sshd 10.
"""
import argparse
import csv
import os
import statistics
import subprocess
import threading
import time

from interlock_proto import Heartbeat, Session, TelemetryClient

RESULTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results")
A = (-0.10, 0.20, 0.30)   # two safe points, far from the operator zone
B = (-0.30, 0.20, 0.30)   # 0.2 m apart: 1500 ms -> peak 0.27 m/s


def ssh(host, cmd, timeout=60):
    try:
        return subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "-n",
                               f"root@{host}", cmd], capture_output=True, text=True,
                              timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return ""


def parse_stats(line: str) -> dict:
    out = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def ready(host, session, hb, tel) -> str:
    hb.start()
    time.sleep(0.4)
    f = tel.wait_for(lambda f: True, 3.0)
    if f and f.mode == "NORMAL":
        return "NORMAL"
    for _ in range(5):
        r = session.reset()
        if r and r.verdict == "ACCEPT":
            time.sleep(0.2)
            return "NORMAL"
        time.sleep(0.5)
    return f.mode if f else "UNKNOWN"


def run_level(host, level, seconds, session, hb, tel):
    state = ready(host, session, hb, tel)
    if state != "NORMAL":
        return {"level": level, "error": f"could not reach NORMAL ({state})"}

    # Put the robot at A first.
    session.move(*A, 2000)
    tel.wait_for(lambda f: not f.moving, 4.0)
    ssh(host, "/data/interlock/interlock_ctl reset-stats")
    sent0, acked0 = hb.sent, hb.acked

    # Load runs in the background (its ssh call blocks while sshd is starved).
    load = None
    if level != "none":
        load = threading.Thread(target=ssh, args=(host, f"/data/interlock/interlock_load -p {level} -t 2 -s {seconds}",
                                                   seconds + 60), daemon=True)
    rtts, timeouts, verdicts = [], 0, {}
    t_end = time.monotonic() + seconds + 3.0
    if load:
        time.sleep(1.0)
        load.start()
    target = B
    while time.monotonic() < t_end:
        t0 = time.monotonic()
        r = session.move(*target, 1500)
        dt = (time.monotonic() - t0) * 1000.0
        if r is None:
            timeouts += 1
        else:
            rtts.append(dt)
            verdicts[r.verdict] = verdicts.get(r.verdict, 0) + 1
            if r.verdict == "ACCEPT":
                target = A if target == B else B
        time.sleep(max(0.0, 1.6 - (time.monotonic() - t0)))
    if load:
        load.join(timeout=seconds + 60)
    sent, acked = hb.sent - sent0, hb.acked - acked0
    time.sleep(1.0)

    stats = parse_stats(ssh(host, "/data/interlock/interlock_ctl stats"))
    count = int(stats.get("count", "0") or 0)
    late = sum(int(stats.get(f"h{b}", "0")) for b in range(3, 8))   # buckets above 1.25 ms
    return {
        "level": level,
        "loop_mean_us": stats.get("mean_us"), "loop_max_us": stats.get("max_us"),
        "late_pct": round(100.0 * late / count, 3) if count else None,
        "overruns": stats.get("overruns"), "periods": count,
        "cmd_rtt_median_ms": round(statistics.median(rtts), 1) if rtts else None,
        "cmd_rtt_max_ms": round(max(rtts), 1) if rtts else None,
        "cmd_timeouts": timeouts, "verdicts": verdicts,
        "heartbeats_acked": acked, "heartbeats_sent": sent,
        "mode_after": stats.get("mode"), "fault_after": stats.get("fault"),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--levels", default="none,10,25,35,45,55,65")
    ap.add_argument("--seconds", type=float, default=8.0)
    args = ap.parse_args()

    tel = TelemetryClient(args.host)
    tel.start()
    hb = Heartbeat(args.host)
    session = Session(args.host)
    hb.bind(session)          # protocol v3: heartbeats carry the planner session
    rows = []
    for level in args.levels.split(","):
        print(f"== load priority {level}", flush=True)
        row = run_level(args.host, level, args.seconds, session, hb, tel)
        print("   ", row, flush=True)
        rows.append(row)
        time.sleep(1.0)
    hb.stop()
    tel.stop()

    os.makedirs(RESULTS, exist_ok=True)
    keys = ["level", "loop_mean_us", "loop_max_us", "late_pct", "overruns", "periods",
            "cmd_rtt_median_ms", "cmd_rtt_max_ms", "cmd_timeouts", "heartbeats_acked",
            "heartbeats_sent", "mode_after", "fault_after", "verdicts"]
    with open(os.path.join(RESULTS, "m4_load.csv"), "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=keys + ["error"], extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)
    lines = ["| load prio | loop mean µs | loop max µs | late % | cmd RTT median / max ms | cmd timeouts | "
             "heartbeats acked / sent | robot after |", "|---|---|---|---|---|---|---|---|"]
    for r in rows:
        if "error" in r:
            lines.append(f"| {r['level']} | {r['error']} |||||||")
            continue
        lines.append(f"| {r['level']} | {r['loop_mean_us']} | {r['loop_max_us']} | {r['late_pct']} | "
                     f"{r['cmd_rtt_median_ms']} / {r['cmd_rtt_max_ms']} | {r['cmd_timeouts']} | "
                     f"{r['heartbeats_acked']} / {r['heartbeats_sent']} | {r['mode_after']} ({r['fault_after']}) |")
    with open(os.path.join(RESULTS, "m4_load.md"), "w") as fh:
        fh.write("\n".join(lines) + "\n")
    print("\n" + "\n".join(lines))


if __name__ == "__main__":
    main()
