"""
studio_faults - M4 fault injection, live QNX timing and recorded evidence for
Interlock Studio (M5).

Everything here acts on the QNX target the same way the M4 experiments do:
over SSH with the on-target tools (interlock_ctl, interlock_load, slay) or
over the normal network protocol. Nothing bypasses Interlock: every fault is
something that could happen in the field, and the dashboard shows how the
QNX side reacts.
"""
import csv
import json
import os
import random
import statistics
import subprocess
import threading
import time

from interlock_proto import Heartbeat, Link, Session, now_us, pack_cmd

RESULTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results")
DEST = "/data/interlock"


def ssh(host, cmd, timeout=20):
    try:
        return subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-n",
                               f"root@{host}", cmd], capture_output=True, text=True,
                              timeout=timeout).stdout
    except (subprocess.TimeoutExpired, OSError):
        return ""


def parse_kv(line):
    out = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


class QnxStats:
    """Polls `interlock_ctl stats` on the target and publishes the control-loop
    histogram. Runs over SSH every `period` seconds; a failed poll (e.g. while a
    CPU hog starves sshd) is simply skipped."""

    BUCKETS = ["≤0.9", "0.9–1.1", "1.1–1.25", "1.25–1.5", "1.5–2", "2–5", "5–20", ">20"]   # ms

    def __init__(self, host, publish, period=2.0):
        self.host, self.publish, self.period = host, publish, period
        threading.Thread(target=self._loop, daemon=True).start()

    def _loop(self):
        while True:
            s = parse_kv(ssh(self.host, f"{DEST}/interlock_ctl stats", timeout=5))
            if s.get("count"):
                self.publish({"type": "qnxstats",
                              "count": int(s["count"]), "mean_us": float(s.get("mean_us", 0)),
                              "max_us": float(s.get("max_us", 0)), "overruns": int(s.get("overruns", 0)),
                              "hist": [int(s.get(f"h{i}", 0)) for i in range(8)],
                              "buckets": self.BUCKETS})
            time.sleep(self.period)


class FaultInjector:
    """The M4 faults, one button each. Every action reports what QNX did."""

    def __init__(self, studio):
        self.st = studio
        self.host = studio.qnx_host
        self.busy = threading.Lock()

    # Measure fault -> BRAKING / SAFE_STOP from telemetry (host-side; includes the
    # telemetry path, so it is an upper bound on what QNX itself needed).
    def _watch_reaction(self, label, t0, timeout=3.0):
        f = self.st.telemetry.wait_for(lambda f: f.received > t0 and f.mode in ("BRAKING", "SAFE_STOP"),
                                       timeout)
        if f is None:
            self.st.emit("fault_result", {"fault": label, "text": "robot kept running (no safe stop observed)"})
        else:
            self.st.emit("fault_result", {"fault": label, "reaction_ms": round((f.received - t0) * 1000, 1),
                                          "text": f"{f.mode} ({f.fault}) seen {round((f.received - t0) * 1000)} ms "
                                                  f"after the fault (incl. telemetry delay)"})

    def run(self, kind, params):
        if not self.busy.acquire(blocking=False):
            return {"ok": False, "error": "another fault is still running"}
        try:
            fn = getattr(self, f"_{kind}", None)
            if fn is None:
                return {"ok": False, "error": f"unknown fault {kind!r}"}
            self.st.emit("fault", {"fault": kind, "params": params})
            threading.Thread(target=self._guarded, args=(fn, params), daemon=True).start()
            return {"ok": True}
        except Exception:
            self.busy.release()
            raise

    def _guarded(self, fn, params):
        try:
            fn(params)
        except Exception as e:   # report, never crash the server
            self.st.emit("fault_result", {"fault": fn.__name__[1:], "text": f"error: {e}"})
        finally:
            self.busy.release()
            # The page unlocks its fault buttons on this event, not on the first result:
            # some faults (CPU hog, person) report early and keep running for seconds.
            self.st.emit("fault_done", {"fault": fn.__name__[1:]})

    def restart_validator(self):
        """Start interlock_validator again on QNX (used by Reset after a kill).
        QNX's sshd keeps the session open while the started process lives, so the
        SSH client is left running in the background and killed after 6 s; the
        validator itself ignores the hang-up (nohup) and keeps running."""
        subprocess.Popen(["timeout", "6", "ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-n",
                          f"root@{self.host}",
                          f"cd {DEST} && nohup ./interlock_validator >> validator.log 2>&1 < /dev/null &"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    # ------------------------------------------------------------ the faults
    def _ai_silent(self, p):
        """The AI planner stops sending heartbeats (crash, hang, network loss)."""
        t0 = time.monotonic()
        self.st.heartbeat.stop()
        self.st.emit("log", {"text": "AI heartbeat stopped (simulated planner crash)"})
        self._watch_reaction("ai_silent", t0)

    def _kill_validator(self, p):
        t0 = time.monotonic()
        ssh(self.host, "slay -f interlock_validator")
        self.st.emit("log", {"text": "validator process killed on QNX (slay)"})
        self._watch_reaction("kill_validator", t0)
        pos = self.st.telemetry.latest.position if self.st.telemetry.latest else (0.0, 0.0, 0.3)
        r = self.st.session.move(*pos, 1000)
        self.st.emit("fault_result", {"fault": "kill_validator",
                                      "text": f"a command now gets {r.verdict if r else 'TIMEOUT'} (fail closed). "
                                              "Press Reset: Studio starts the validator again and resumes"})

    def _cpu_load(self, p):
        prio = int(p.get("priority", 35))
        secs = max(1, min(20, int(p.get("seconds", 6))))
        # Fresh statistics, so the result shows the control loop DURING this load only
        # (the controller's own counters also hold earlier virtual-machine pauses).
        ssh(self.host, f"{DEST}/interlock_ctl reset-stats", timeout=5)
        self.st.emit("log", {"text": f"CPU hog: 2 threads at QNX priority {prio} for {secs} s "
                                     "(control loop runs at priority 50)"})
        ssh(self.host, f"{DEST}/interlock_load -p {prio} -t 2 -s {secs}", timeout=secs + 60)
        s = parse_kv(ssh(self.host, f"{DEST}/interlock_ctl stats", timeout=10))
        worst = f"{float(s['max_us']) / 1000:.1f} ms" if s.get("max_us") else "?"
        mode, fault = s.get("mode", "?"), s.get("fault", "?")
        if mode == "NORMAL":
            effect = "the robot kept running (NORMAL)"
        elif fault == "HEARTBEAT_LOST":
            effect = (f"robot {mode} (HEARTBEAT_LOST): the hog starved the network path below it, so the "
                      "AI heartbeat stopped reaching the watchdog and QNX stopped the robot safely")
        else:
            effect = f"robot {mode} ({fault})"
        self.st.emit("fault_result", {"fault": f"cpu_load@{prio}",
                                      "text": f"load ended: worst 1 ms control-loop period during the load {worst}; "
                                              f"{effect}"})

    def _stale(self, p):
        pos = self.st.telemetry.latest.position
        r = self.st.session.move(pos[0], pos[1], pos[2], 1000, sent_us=now_us() - 300_000)
        self.st.emit("fault_result", {"fault": "stale",
                                      "text": f"command sent 300 ms ago -> {r.verdict if r else 'TIMEOUT'}"
                                              + (f" ({r.measured:.0f} ms late, limit {r.limit:.0f} ms)" if r else "")})

    def _stranger(self, p):
        s = Session(self.host)
        hb = Heartbeat(self.host)
        hb.bind(s)
        r1 = s.move(0.0, 0.1, 0.3, 2000)
        r2 = s.reset()
        hb.start()
        time.sleep(1.0)
        hb.stop()
        self.st.emit("fault_result", {"fault": "stranger",
                                      "text": f"second program: command {r1.verdict if r1 else 'TIMEOUT'}, "
                                              f"RESET {r2.verdict if r2 else 'TIMEOUT'}, "
                                              f"heartbeats acknowledged {hb.acked}/{hb.sent}"})

    # ------------------------------------------------------------ M7: people
    PERSON_HALF = 0.08   # a 16 cm x 16 cm footprint

    def _person_walk(self, p):
        """A person walks from the operator side (+x) onto the robot's path.
        The sensor reports every 50 ms; QNX alone decides whether to brake."""
        tel = self.st.telemetry.latest
        if tel is None:
            self.st.emit("fault_result", {"fault": "person_walk", "text": "no telemetry from QNX"})
            return
        pos, moving = tel.position, tel.moving
        if moving:   # aim at a point ahead of the robot on its approved segment
            end = tel.segment_end
            tx, ty = pos[0] + 0.6 * (end[0] - pos[0]), pos[1] + 0.6 * (end[1] - pos[1])
        else:
            tx, ty = pos[0] + 0.05, pos[1]
        tx, ty = max(-0.42, min(0.42, tx)), max(-0.42, min(0.42, ty))
        h, sx, steps = self.PERSON_HALF, 0.70, 24          # from just outside the cell, ~1.2 s
        t0 = time.monotonic()
        self.st.emit("log", {"text": "a person walks into the cell (sensor reports every 50 ms)"})
        for i in range(1, steps + 1):
            x = sx + (tx - sx) * i / steps
            self.st.sensor.set((x - h, ty - h, x + h, ty + h))
            self.st.sensor.report_once()
            f = self.st.telemetry.latest
            if f is not None and f.received > t0 and f.mode != "NORMAL":
                break          # the person stops where they are when the robot reacts
            time.sleep(0.05)
        zone = self.st.sensor.zone

        if not moving:
            self.st.emit("fault_result", {"fault": "person_walk",
                                          "text": "the robot was idle: it stays still, and QNX now refuses "
                                                  "any move that would come near the person (REJECT_PERSON)"})
            return
        brake = self.st.telemetry.wait_for(
            lambda f: f.received > t0 and f.fault == "PERSON_IN_PATH", 3.0)
        if brake is None:
            self.st.emit("fault_result", {"fault": "person_walk",
                                          "text": "no protective stop: the robot's remaining path never came "
                                                  "within the separation distance of the person"})
            return
        stop = self.st.telemetry.wait_for(
            lambda f: f.received >= brake.received and f.mode == "SAFE_STOP", 3.0) or self.st.telemetry.latest
        gap = _gap_to_box(stop.position, zone) if zone else float("nan")
        if brake.speed < 0.01:
            # The robot was between two moves when QNX saw the person: it never started toward them.
            how = "QNX held the robot before its next move could start toward the person"
        else:
            how = f"braking from {brake.speed:.2f} m/s"
        self.st.emit("fault_result", {
            "fault": "person_walk", "reaction_ms": round((brake.received - t0) * 1000, 1),
            "text": f"protective stop by QNX (PERSON_IN_PATH): {how}; "
                    f"robot stopped {gap:.2f} m from the person (needed at least 0.10 m clearance)"})

    def _person_leave(self, p):
        self.st.sensor.set(None)
        r = self.st.sensor.report_once()
        self.st.emit("fault_result", {"fault": "person_leave",
                                      "text": f"the person left: sensor reports the area clear "
                                              f"({r.verdict if r else 'TIMEOUT'}). Press Reset to continue."})

    def _fuzz(self, p):
        n = max(10, min(2000, int(p.get("count", 300))))
        rng = random.Random()
        link = Link(self.host, timeout=0.3)
        counts = {}
        for _ in range(n):
            kind = rng.random()
            if kind < 0.4:
                pkt = bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 80)))
            else:
                base = bytearray(pack_cmd(rng.getrandbits(31), rng.uniform(-1, 1), rng.uniform(-1, 1),
                                          rng.uniform(-0.2, 1), rng.choice([0, 20, 500, 3000, 99999]),
                                          session=rng.getrandbits(32)))
                if kind < 0.7:
                    base[rng.randrange(len(base))] ^= 1 << rng.randrange(8)
                pkt = bytes(base)
            r = link.request(pkt)
            v = r.verdict if r else "TIMEOUT"
            counts[v] = counts.get(v, 0) + 1
        accepted = counts.get("ACCEPT", 0)
        self.st.emit("fault_result", {"fault": "fuzz", "counts": counts,
                                      "text": f"{n} random/corrupted messages: {accepted} accepted; "
                                              + ", ".join(f"{k} {v}" for k, v in sorted(counts.items(), key=lambda kv: -kv[1]))})


def _gap_to_box(p, zone):
    """Horizontal distance (m) from point p to the footprint zone = (x0, y0, x1, y1)."""
    dx = max(zone[0] - p[0], 0.0, p[0] - zone[2])
    dy = max(zone[1] - p[1], 0.0, p[1] - zone[3])
    return (dx * dx + dy * dy) ** 0.5


def load_evidence():
    """Recorded M4 and M7 results from results/ for the Evidence tab."""
    ev = {}
    for name in ("heartbeat", "validator", "fuzz", "safe", "coldstart"):
        try:
            with open(os.path.join(RESULTS, f"m4_{name}.json")) as fh:
                ev[name] = json.load(fh)
        except (OSError, ValueError):
            pass
    try:
        with open(os.path.join(RESULTS, "m4_load.csv")) as fh:
            ev["load"] = list(csv.DictReader(fh))
    except OSError:
        pass
    try:
        with open(os.path.join(RESULTS, "m7_person.json")) as fh:
            ev["person"] = _person_summary(json.load(fh))
    except (OSError, ValueError, KeyError):
        pass
    return ev


def _dist(values):
    """min / median / p95 / max in the shape the Evidence tab draws."""
    v = sorted(values)
    if not v:
        return {"n": 0}
    p95 = v[min(len(v) - 1, int(round(0.95 * (len(v) - 1))))]   # nearest sample
    return {"n": len(v), "min": v[0], "median": round(statistics.median(v), 3), "p95": p95, "max": v[-1]}


def _person_summary(data):
    """M7: a person steps in front of a full-speed move, repeated."""
    trials = data["trials"]
    ok = [t for t in trials if t.get("detect_ms") is not None and t.get("stop_gap_m") is not None]
    return {"trials": len(trials), "failed": len(trials) - len(ok), "clearance_m": data.get("clearance_m"),
            "frames": sum(t.get("frames", 0) for t in ok),
            "detect_ms": _dist([t["detect_ms"] for t in ok]),
            "speed_at_brake": _dist([t["speed_at_brake"] for t in ok]),
            "stop_gap_m": _dist([t["stop_gap_m"] for t in ok]),
            "min_gap_m": min((t["min_gap_m"] for t in ok), default=None)}
