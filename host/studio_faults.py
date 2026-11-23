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

    def reset(self):
        ssh(self.host, f"{DEST}/interlock_ctl reset-stats", timeout=5)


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
        r = self.st.session.move(*self.st.telemetry.latest.position, 1000)
        self.st.emit("fault_result", {"fault": "kill_validator",
                                      "text": f"a command now gets {r.verdict if r else 'TIMEOUT'} (fail closed)"})

    def _restart_validator(self, p):
        subprocess.run(["timeout", "6", "ssh", "-o", "BatchMode=yes", "-n", f"root@{self.host}",
                        f"cd {DEST} && ./interlock_validator >> validator.log 2>&1 < /dev/null & sleep 1"],
                       capture_output=True)
        self.st.emit("fault_result", {"fault": "restart_validator",
                                      "text": "validator restarted; press Reset to resume (a new planner session opens)"})

    def _cpu_load(self, p):
        prio = int(p.get("priority", 35))
        secs = max(1, min(20, int(p.get("seconds", 6))))
        t0 = time.monotonic()
        threading.Thread(target=self._watch_reaction, args=(f"cpu_load@{prio}", t0, secs + 2.0), daemon=True).start()
        self.st.emit("log", {"text": f"CPU hog: 2 threads at QNX priority {prio} for {secs} s"})
        ssh(self.host, f"{DEST}/interlock_load -p {prio} -t 2 -s {secs}", timeout=secs + 60)
        s = parse_kv(ssh(self.host, f"{DEST}/interlock_ctl stats", timeout=10))
        self.st.emit("fault_result", {"fault": f"cpu_load@{prio}",
                                      "text": f"load ended; worst control-loop period so far {s.get('max_us', '?')} µs, "
                                              f"robot {s.get('mode', '?')} ({s.get('fault', '?')})"})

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


def load_evidence():
    """Recorded M4 results from results/ for the Evidence tab."""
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
    return ev
