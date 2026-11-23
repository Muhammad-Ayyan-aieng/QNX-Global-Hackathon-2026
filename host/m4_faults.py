#!/usr/bin/env python3
"""
M4 fault-injection and evidence runs against Interlock RT on QNX 8.0.

    python3 host/m4_faults.py <qnx-ip> [heartbeat|validator|fuzz|safe|coldstart|all] [-n N]

  heartbeat  N times: stop the AI heartbeat mid-move; from the QNX logs measure
             how old the last heartbeat was at detection, and how long after
             the watchdog the controller started braking
  validator  N times: kill the validator mid-move (timestamped on QNX); measure
             time to detection and to braking; restart it
  fuzz       N random / corrupted / structurally valid but random messages;
             nothing unsafe may ever be accepted, no process may die, and the
             robot must stay on approved segments (telemetry invariant)
  safe       N random SAFE moves; none may be rejected (false rejections)
  coldstart  validator decision time for the first commands after a fresh
             start, with and without the memory-lock + warm-up fix (-W)

Results go to results/m4_<test>.json and results/m4_summary.md.
"""
import argparse
import json
import math
import os
import random
import re
import statistics
import subprocess
import threading
import time

from interlock_proto import Heartbeat, Session, TelemetryClient, pack_cmd, pack_ctrl, MAGIC, VERSION
from planner import OPERATOR_ZONE, WORKSPACE
import interlock_proto as P

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
RESULTS = os.path.join(REPO, "results")
LIMITS = {"v": 0.5, "a": 1.0, "dmin": 50, "dmax": 10000}


# ---------------------------------------------------------------- helpers
def ssh(host, cmd, timeout=30):
    try:
        return subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "-n",
                               f"root@{host}", cmd], capture_output=True, text=True,
                              timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return ""


def ssh_bg(host, cmd, timeout=6):
    """Start something on QNX that keeps running after ssh returns."""
    subprocess.run(["timeout", str(timeout), "ssh", "-o", "BatchMode=yes", "-n", f"root@{host}", cmd],
                   capture_output=True)


def deploy(env=None):
    e = dict(os.environ, **(env or {}))
    subprocess.run(["bash", os.path.join(REPO, "scripts", "deploy.sh")], env=e,
                   capture_output=True, timeout=240)


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def seg_hits_box(p0, p1, box):
    tmin, tmax = 0.0, 1.0
    for i in range(3):
        d = p1[i] - p0[i]
        lo, hi = box["min"][i], box["max"][i]
        if abs(d) < 1e-9:
            if p0[i] < lo or p0[i] > hi:
                return False
        else:
            t1, t2 = sorted(((lo - p0[i]) / d, (hi - p0[i]) / d))
            tmin, tmax = max(tmin, t1), min(tmax, t2)
            if tmin > tmax:
                return False
    return True


def inside(p, box, margin=0.0):
    return all(lo - margin <= v <= hi + margin for v, lo, hi in zip(p, box["min"], box["max"]))


def pct(values, q):
    s = sorted(values)
    return s[min(len(s) - 1, int(round(q / 100.0 * (len(s) - 1))))] if s else None


def summary(values):
    if not values:
        return {"n": 0}
    return {"n": len(values), "min": round(min(values), 3), "median": round(statistics.median(values), 3),
            "p95": round(pct(values, 95), 3), "max": round(max(values), 3)}


class Rig:
    """Heartbeats + session + telemetry, with helpers to get to NORMAL and move."""

    def __init__(self, host):
        self.host = host
        self.tel = TelemetryClient(host)
        self.tel.start()
        self.hb = Heartbeat(host)
        self.s = Session(host)
        self.hb.bind(self.s)      # protocol v3: one planner session

    def ready(self):
        self.hb.start()
        time.sleep(0.4)
        for _ in range(8):
            f = self.tel.wait_for(lambda f: True, 2.0)
            if f and f.mode == "NORMAL":
                return True
            r = self.s.reset()
            if r and r.verdict == "ACCEPT":
                t = time.monotonic()
                if self.tel.wait_for(lambda f: f.received > t and f.mode == "NORMAL", 1.0):
                    return True
            time.sleep(0.5)
        return False

    def move_and_wait(self, target, ms):
        t = time.monotonic()
        r = self.s.move(*target, ms)
        if r and r.verdict == "ACCEPT":
            self.tel.wait_for(lambda f: f.received > t and not f.moving and dist(f.position, target) < 1e-3,
                              ms / 1000.0 * 1.2 + 2.0)
        return r

    def close(self):
        self.hb.stop()
        self.tel.stop()


A, B = (-0.05, 0.30, 0.30), (-0.40, 0.30, 0.30)   # long safe shuttle, clear of the zone


# ---------------------------------------------------------------- experiments
def exp_heartbeat(host, n):
    rig = Rig(host)
    ages, brake_lags, failed = [], [], 0
    rx_wd = re.compile(r"\[\s*([\d.]+) ms\] FAULT HEARTBEAT_LOST: last heartbeat \d+ was (\d+) ms ago")
    rx_ct = re.compile(r"\[\s*([\d.]+) ms\] FAULT HEARTBEAT_LOST while moving")
    for i in range(n):
        if not rig.ready():
            failed += 1
            continue
        start = rig.tel.latest.position if rig.tel.latest else A
        target = A if dist(start, B) < dist(start, A) else B
        rig.s.move(*target, 3000)
        time.sleep(0.6 + random.random() * 1.2)          # stop at a random point mid-move
        rig.hb.stop()
        time.sleep(1.2)
        wd = rx_wd.findall(ssh(host, "tail -3 /data/interlock/watchdog.log"))
        ct = rx_ct.findall(ssh(host, "tail -4 /data/interlock/controller.log"))
        if wd and ct:
            t_wd, age = float(wd[-1][0]), int(wd[-1][1])
            ages.append(age)
            brake_lags.append(float(ct[-1]) - t_wd)
        else:
            failed += 1
        print(f"  heartbeat trial {i + 1}/{n}: detected at age {ages[-1] if ages else '?'} ms, "
              f"brake {brake_lags[-1] if brake_lags else '?'} ms after watchdog", flush=True)
    rig.close()
    return {"trials": n, "failed": failed,
            "heartbeat_age_at_detection_ms": summary(ages),
            "watchdog_to_brake_ms": summary(brake_lags),
            "timeout_ms": 200, "watchdog_period_ms": 10}


def exp_validator(host, n):
    rig = Rig(host)
    det, brake, failed = [], [], 0
    rx_wd = re.compile(r"\[\s*([\d.]+) ms\] FAULT VALIDATOR_DOWN")
    rx_ct = re.compile(r"\[\s*([\d.]+) ms\] FAULT VALIDATOR_DOWN while moving")
    for i in range(n):
        if not rig.ready():
            failed += 1
            continue
        start = rig.tel.latest.position if rig.tel.latest else A
        target = A if dist(start, B) < dist(start, A) else B
        rig.s.move(*target, 3000)
        time.sleep(0.8)
        out = ssh(host, "/data/interlock/interlock_ctl now; slay -f interlock_validator")
        try:
            t_kill = float(out.split()[0])
        except (IndexError, ValueError):
            failed += 1
            continue
        time.sleep(1.0)
        wd = rx_wd.findall(ssh(host, "tail -3 /data/interlock/watchdog.log"))
        ct = rx_ct.findall(ssh(host, "tail -3 /data/interlock/controller.log"))
        if wd and ct:
            det.append(float(wd[-1]) - t_kill)
            brake.append(float(ct[-1]) - t_kill)
        else:
            failed += 1
        print(f"  validator trial {i + 1}/{n}: detected {det[-1] if det else '?'} ms, "
              f"braking {brake[-1] if brake else '?'} ms after kill", flush=True)
        ssh_bg(host, "cd /data/interlock && ./interlock_validator >> validator.log 2>&1 < /dev/null & sleep 1")
        time.sleep(0.5)
    rig.close()
    return {"trials": n, "failed": failed, "kill_to_detection_ms": summary(det),
            "kill_to_brake_ms": summary(brake), "watchdog_period_ms": 10}


def exp_fuzz(host, n):
    """Garbage, bit-flipped and structurally valid random messages."""
    rig = Rig(host)
    rig.ready()
    frames = []
    rig.tel.on_frame = frames.append
    rng = random.Random(2026)
    link = P.Link(host, timeout=0.3)
    seq = P.initial_seq() + 1000
    counts, unsafe_accepts, timeouts, approved = {}, 0, 0, [rig.tel.latest.segment_end]
    for i in range(n):
        kind = rng.choice(["random", "bitflip", "structured", "structured", "control"])
        expect_unsafe = True
        if kind == "random":
            pkt = bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 120)))
        elif kind == "bitflip":
            seq += 1
            base = bytearray(pack_cmd(seq, 0.0, 0.1, 0.3, 1000, session=rig.s.session_id))
            for _ in range(rng.randint(1, 3)):
                base[rng.randrange(len(base))] ^= 1 << rng.randrange(8)
            pkt = bytes(base)
        elif kind == "control":
            seq += 1
            # random type, and a random (wrong) or no session: must never take over
            pkt = pack_ctrl(rng.choice([2, 3, 4, 5, 6, 7, 99]), seq,
                            session=rng.choice([0, rng.getrandbits(32)]))
            expect_unsafe = False   # heartbeats / resets / status are not moves
        else:
            seq += 1
            pick = rng.random()
            coord = lambda: rng.choice([rng.uniform(-0.8, 0.8), float("nan"), float("inf"),
                                        -float("inf"), rng.uniform(-1e6, 1e6), 0.0])
            x, y, z = (coord() for _ in range(3)) if pick < 0.5 else (
                rng.uniform(-0.55, 0.55), rng.uniform(-0.55, 0.55), rng.uniform(-0.05, 0.85))
            ms = rng.choice([0, 1, 49, 50, 51, 100, 500, 2000, 9999, 10000, 10001, 2**32 - 1])
            pkt = pack_cmd(seq, x, y, z, ms, session=rig.s.session_id)
            tgt = (x, y, z)
            # Position-independent certainly-unsafe conditions:
            bad = (any(math.isnan(v) or math.isinf(v) for v in tgt) or not inside(tgt, WORKSPACE)
                   or inside(tgt, OPERATOR_ZONE) or ms < LIMITS["dmin"] or ms > LIMITS["dmax"])
            expect_unsafe = bad
        r = link.request(pkt)
        if r is None:
            timeouts += 1
            continue
        counts[r.verdict] = counts.get(r.verdict, 0) + 1
        if r.verdict == "ACCEPT":
            if kind in ("random", "bitflip") or (kind == "structured" and expect_unsafe):
                unsafe_accepts += 1
            if kind == "structured" and not expect_unsafe:
                approved.append((x, y, z))
                time.sleep(ms / 1000.0 * 1.2 + 0.1)   # let it finish; no BUSY storm
        if i % 500 == 0:
            print(f"  fuzz {i}/{n}: {counts}", flush=True)
    time.sleep(0.5)
    alive = ssh(host, "pidin | grep -c interlock_").strip()
    bad_seg = sum(1 for f in frames if f.mode != "UNKNOWN" and not any(dist(f.segment_end, t) < 1e-3 for t in approved))
    in_zone = sum(1 for f in frames if inside(f.position, OPERATOR_ZONE))
    rig.close()
    return {"messages": n, "verdicts": counts, "timeouts": timeouts,
            "unsafe_or_garbage_accepted": unsafe_accepts, "interlock_processes_alive": alive,
            "telemetry_frames": len(frames), "frames_on_unapproved_segment": bad_seg,
            "frames_in_operator_zone": in_zone}


def exp_safe(host, n):
    """Random moves that respect every limit with a 30 % margin: none may be rejected."""
    rig = Rig(host)
    rig.ready()
    rng = random.Random(7)
    verdicts, rejected = {}, []
    for i in range(n):
        p = rig.tel.latest.position
        for _ in range(1000):
            t = tuple(min(hi - 0.02, max(lo + 0.02, p[k] + rng.uniform(-0.15, 0.15)))
                      for k, (lo, hi) in enumerate(zip(WORKSPACE["min"], WORKSPACE["max"])))
            if not seg_hits_box(p, t, OPERATOR_ZONE) and dist(p, t) > 0.005:
                break
        d = dist(p, t)
        T = max(4 * d / LIMITS["v"] / 2, 2 * math.sqrt(d / LIMITS["a"]), LIMITS["dmin"] / 1000) * 1.3
        ms = min(LIMITS["dmax"], int(math.ceil(T * 1000)))
        r = rig.move_and_wait(t, ms)
        v = r.verdict if r else "TIMEOUT"
        verdicts[v] = verdicts.get(v, 0) + 1
        if v != "ACCEPT":
            rejected.append({"from": p, "to": t, "ms": ms, "verdict": v,
                             "measured": r.measured if r else None})
        if (i + 1) % 25 == 0:
            print(f"  safe moves {i + 1}/{n}: {verdicts}", flush=True)
    rig.close()
    return {"moves": n, "verdicts": verdicts, "false_rejections": len(rejected), "examples": rejected[:5]}


def exp_coldstart(host, n):
    out = {}
    for label, opts in (("cold (-W: no lock, no warm-up)", "-W"), ("warm (mlockall + warm-up)", "")):
        firsts, seconds = [], []
        for i in range(n):
            deploy({"VALIDATOR_OPTS": opts})
            # Protocol v3: open a session first (pre-session heartbeats, RESET), so the
            # first COMMAND runs the full rule path; time that first command.
            s = Session(host)
            hb = Heartbeat(host)
            hb.bind(s)
            hb.start()
            time.sleep(0.3)
            s.reset()
            r1 = s.move(0.05, 0.05, 0.30, 1000)    # first command after a fresh start
            r2 = s.move(0.05, 0.05, 0.30, 1000)    # second (robot busy: rules still run first)
            hb.stop()
            if r1 and r2 and r1.verdict == "ACCEPT":
                firsts.append(r1.validate_ns / 1000.0)
                seconds.append(r2.validate_ns / 1000.0)
            print(f"  {label} start {i + 1}/{n}: first {firsts[-1] if firsts else '?'} us, "
                  f"second {seconds[-1] if seconds else '?'} us", flush=True)
        out[label] = {"first_command_us": summary(firsts), "second_command_us": summary(seconds),
                      "note": "protocol v3: measured on the first COMMAND after a fresh start "
                              "(heartbeats and the opening RESET come before it)"}
    deploy()   # leave the default (warm) build running
    return out


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("test", nargs="?", default="all")
    ap.add_argument("-n", type=int, default=None)
    args = ap.parse_args()
    os.environ.setdefault("QNX_IP", args.host)

    plan = {"heartbeat": (exp_heartbeat, 20), "validator": (exp_validator, 10),
            "fuzz": (exp_fuzz, 3000), "safe": (exp_safe, 100), "coldstart": (exp_coldstart, 5)}
    tests = list(plan) if args.test == "all" else [args.test]
    os.makedirs(RESULTS, exist_ok=True)
    for name in tests:
        fn, default_n = plan[name]
        print(f"== {name}", flush=True)
        if name != "coldstart":
            deploy()
        res = fn(args.host, args.n or default_n)
        res["date"] = time.strftime("%Y-%m-%d %H:%M")
        with open(os.path.join(RESULTS, f"m4_{name}.json"), "w") as fh:
            json.dump(res, fh, indent=2)
        print(json.dumps(res, indent=2), flush=True)


if __name__ == "__main__":
    main()
