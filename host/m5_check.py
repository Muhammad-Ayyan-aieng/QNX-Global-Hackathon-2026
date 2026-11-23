#!/usr/bin/env python3
"""
M5 check: drive Interlock Studio exactly like the browser does (HTTP + the
Server-Sent Events stream) and verify each feature against the live QNX target.

    python3 host/m5_check.py [--studio http://127.0.0.1:8080] [--ollama]

Studio must already be running (python3 host/studio.py <qnx-ip>).

Checks
  S1  page, state and evidence endpoints respond; evidence holds the M4 results
  S2  live QNX loop histogram arrives (qnxstats events from interlock_ctl)
  S3  scripted mission through Studio completes (protocol v3 session)
  S4  faults: stale command -> REJECT_STALE; second program refused;
      300 fuzzed packets -> 0 accepted
  S5  AI goes silent -> robot reaches BRAKING/SAFE_STOP; Reset recovers
  S6  validator killed -> safe stop and fail-closed command; restart + Reset recovers
  S7  CPU hog at priority 45 (above validator, below controller) -> robot stops safely
  S8  (--ollama) live local-AI mission through Studio: plan produced, every
      proposal judged on QNX
"""
import argparse
import json
import queue
import sys
import threading
import time
import urllib.request

results = []


def check(name, cond, detail=""):
    results.append((name, bool(cond)))
    print(f"  [{'PASS' if cond else 'FAIL'}] {name}{'  - ' + detail if detail else ''}", flush=True)


class StudioClient:
    def __init__(self, base):
        self.base = base.rstrip("/")
        self.events = queue.Queue()
        threading.Thread(target=self._listen, daemon=True).start()
        time.sleep(0.5)

    def _listen(self):
        with urllib.request.urlopen(self.base + "/events", timeout=600) as r:
            for raw in r:
                line = raw.decode().strip()
                if line.startswith("data: "):
                    self.events.put(json.loads(line[6:]))

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=10) as r:
            return json.load(r)

    def post(self, path, body=None):
        req = urllib.request.Request(self.base + path, data=json.dumps(body or {}).encode(),
                                     headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.load(r)

    def drain(self):
        while not self.events.empty():
            self.events.get_nowait()

    def wait(self, pred, timeout):
        """Collect events until pred(event) is true; return (match, all events seen)."""
        seen, end = [], time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                ev = self.events.get(timeout=0.2)
            except queue.Empty:
                continue
            if ev.get("type") != "telemetry":
                seen.append(ev)
            if pred(ev):
                return ev, seen
        return None, seen

    def mode(self):
        ev, _ = self.wait(lambda e: e.get("type") == "telemetry", 3)
        return ev["mode"] if ev else None

    def recover(self):
        """Heartbeat on + Reset until NORMAL (what a user does after a fault)."""
        self.post("/api/heartbeat", {"on": True})
        time.sleep(0.5)
        for _ in range(6):
            r = self.post("/api/reset")
            if r.get("ok"):
                return True
            time.sleep(0.7)
        return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--studio", default="http://127.0.0.1:8080")
    ap.add_argument("--ollama", action="store_true")
    args = ap.parse_args()
    c = StudioClient(args.studio)

    print("S1  endpoints")
    st = c.get("/api/state")
    ev = c.get("/api/evidence")
    page = urllib.request.urlopen(args.studio + "/", timeout=5).read()
    check("state endpoint", "planners" in st, ", ".join(f"{k}={v['available']}" for k, v in st["planners"].items()))
    check("page served with the M4 tabs", b"Faults (M4)" in page and b"Evidence (M4)" in page, f"{len(page)} bytes")
    check("evidence holds the M4 results", all(k in ev for k in ("heartbeat", "validator", "fuzz", "safe", "load")),
          ", ".join(sorted(ev)))

    print("S2  live QNX loop histogram")
    e, _ = c.wait(lambda e: e.get("type") == "qnxstats", 8)
    check("qnxstats event from interlock_ctl", e is not None,
          f"{e['count']} periods, mean {e['mean_us']} us, worst {e['max_us']} us" if e else "")

    print("S3  scripted mission")
    c.recover()
    c.drain()
    c.post("/api/run", {"planner": "scripted"})
    e, seen = c.wait(lambda e: e.get("type") == "done", 60)
    check("scripted mission completes", e is not None and e["result"] == "completed", json.dumps(e))

    print("S4  faults that must be refused")
    # Our planner must own the robot first: with no session, a stranger's
    # pre-session heartbeats are (correctly) accepted.
    check("planner owns the robot before the stranger test", c.recover())
    c.drain()
    c.post("/api/fault", {"kind": "stale"})
    e, _ = c.wait(lambda e: e.get("type") == "fault_result", 10)
    check("stale command rejected", e and "REJECT_STALE" in e["text"], e["text"] if e else "")
    c.post("/api/fault", {"kind": "stranger"})
    e, _ = c.wait(lambda e: e.get("type") == "fault_result", 15)
    check("second program refused", e and e["text"].count("REJECT_SESSION") == 2 and "acknowledged 0/" in e["text"],
          e["text"] if e else "")
    c.post("/api/fault", {"kind": "fuzz", "params": {"count": 300}})
    e, _ = c.wait(lambda e: e.get("type") == "fault_result", 60)
    check("300 fuzzed packets: none accepted", e and e.get("counts", {}).get("ACCEPT", 0) == 0, e["text"] if e else "")

    print("S5  AI goes silent")
    c.drain()
    c.post("/api/fault", {"kind": "ai_silent"})
    e, _ = c.wait(lambda e: e.get("type") == "fault_result", 10)
    check("robot reaches a safe stop", e and "reaction_ms" in e, e["text"] if e else "")
    check("Reset recovers", c.recover())

    print("S6  validator killed")
    c.drain()
    c.post("/api/fault", {"kind": "kill_validator"})
    e1, seen = c.wait(lambda e: e.get("type") == "fault_result" and "fail closed" in e.get("text", ""), 15)
    reaction = [x for x in seen if x.get("type") == "fault_result" and "reaction_ms" in x]
    check("robot reaches a safe stop", bool(reaction), reaction[0]["text"] if reaction else "")
    check("commands fail closed", e1 and "REJECT_UNAVAILABLE" in e1["text"], e1["text"] if e1 else "")
    c.post("/api/fault", {"kind": "restart_validator"})
    c.wait(lambda e: e.get("type") == "fault_result", 15)
    check("restart + Reset recovers", c.recover())

    print("S7  CPU hog at priority 45")
    c.drain()
    c.post("/api/fault", {"kind": "cpu_load", "params": {"priority": 45, "seconds": 6}})
    _, seen = c.wait(lambda e: e.get("type") == "fault_result" and "load ended" in e.get("text", ""), 90)
    texts = [x["text"] for x in seen if x.get("type") == "fault_result"]
    check("robot stops safely while the AI is cut off", any("SAFE_STOP" in t or "BRAKING" in t for t in texts),
          " | ".join(texts))
    check("Reset recovers after the load", c.recover())

    if args.ollama:
        print("S8  live local-AI mission through Studio")
        c.drain()
        r = c.post("/api/run", {"planner": "ollama"})
        e, seen = c.wait(lambda e: e.get("type") == "done", 600)
        plans = [x for x in seen if x.get("type") == "plan"]
        decisions = [x for x in seen if x.get("type") == "decision"]
        for d in decisions:
            m = d["move"]
            print(f"      {m['label']:<14} {str(m['target']):<26} {m['duration_ms']:>8} ms -> {d['verdict']}")
        check("the local model produced a plan", r.get("ok") and bool(plans),
              f"{len(plans)} plan(s); model {plans[0]['meta'].get('model') if plans else '?'}")
        check("every proposal judged by Interlock on QNX", e is not None and e["proposed"] == len(decisions) >= 1,
              json.dumps(e))

    passed = sum(ok for _, ok in results)
    print(f"\n{passed}/{len(results)} checks passed")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
