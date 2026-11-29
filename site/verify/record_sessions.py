#!/usr/bin/env python3
"""
Record real Interlock Studio sessions (every event Studio streams from the QNX target) for the
GitHub Pages replay. Needs Studio running against the QNX target:

    python3 site/verify/record_sessions.py [--studio http://127.0.0.1:8090] [--ollama]

Writes site/data/sessions.json (scene, evidence and one event list per scenario). Nothing is
edited or synthesized: the replay plays these events back with their recorded timing.
"""
import argparse
import json
import os
import threading
import time
import urllib.request

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "sessions.json")


class Rec:
    def __init__(self, base):
        self.base = base
        self.events, self.lock, self.t0, self.on = [], threading.Lock(), 0.0, False
        self.tel = {}
        threading.Thread(target=self._sse, daemon=True).start()
        time.sleep(1.5)

    def _sse(self):
        with urllib.request.urlopen(self.base + "/events") as r:
            for raw in r:
                line = raw.decode().strip()
                if not line.startswith("data: "):
                    continue
                ev = json.loads(line[6:])
                if ev["type"] == "telemetry":
                    self.tel = ev
                with self.lock:
                    if self.on:
                        self.events.append({"t": round(time.monotonic() - self.t0, 3), **ev})

    def get(self, path):
        return json.loads(urllib.request.urlopen(self.base + path, timeout=30).read())

    def post(self, path, body=None):
        req = urllib.request.Request(self.base + path, data=json.dumps(body or {}).encode(),
                                     headers={"Content-Type": "application/json"})
        return json.loads(urllib.request.urlopen(req, timeout=60).read())

    def ready(self):
        """Off the record: AI alive, nobody in the cell, robot NORMAL."""
        self.post("/api/stop")
        self.post("/api/heartbeat", {"on": True})
        time.sleep(0.4)
        self.post("/api/fault", {"kind": "person_leave", "params": {}})
        time.sleep(0.6)
        for _ in range(10):
            if self.post("/api/reset").get("ok"):
                break
            time.sleep(0.7)
        time.sleep(1.0)

    def start(self):
        with self.lock:
            self.events, self.t0, self.on = [], time.monotonic(), True

    def stop(self):
        with self.lock:
            self.on = False
            return list(self.events)

    def until(self, cond, timeout):
        t = time.monotonic()
        while time.monotonic() - t < timeout:
            with self.lock:
                evs = list(self.events)
            if cond(evs, self.tel):
                return True
            time.sleep(0.05)
        return False

    def fault(self, kind, params=None, timeout=30):
        n = len(self.events)
        self.post("/api/fault", {"kind": kind, "params": params or {}})
        self.until(lambda evs, _: any(e["type"] == "fault_done" for e in evs[n:]), timeout)


def has(type_, **kw):
    return lambda evs, _: any(e["type"] == type_ and all(e.get(k) == v for k, v in kw.items()) for e in evs)


def scenarios(r, ollama):
    def mission():
        r.post("/api/run", {"planner": "scripted"})
        r.until(has("done"), 60); time.sleep(1.5)

    def ai_silent():
        r.post("/api/run", {"planner": "scripted"})
        r.until(lambda e, t: t.get("moving") and t.get("speed", 0) > 0.3, 20)
        r.fault("ai_silent"); time.sleep(2.0)
        r.post("/api/heartbeat", {"on": True}); time.sleep(0.6)
        r.post("/api/reset"); time.sleep(1.5)

    def person():
        r.post("/api/run", {"planner": "scripted"})

        def early_on_inspection_move(_, t):
            if not t.get("moving"):
                return False
            s0, s1, p = t["segment_start"], t["segment_end"], t["position"]
            L = ((s1[0] - s0[0]) ** 2 + (s1[1] - s0[1]) ** 2) ** 0.5
            d = ((p[0] - s0[0]) ** 2 + (p[1] - s0[1]) ** 2) ** 0.5
            return s1[0] > 0.3 and s1[1] < -0.3 and L > 0.5 and 0.08 < d / L < 0.3
        r.until(early_on_inspection_move, 30)
        r.fault("person_walk"); time.sleep(2.0)
        r.fault("person_leave"); time.sleep(0.8)
        r.post("/api/reset"); time.sleep(1.5)

    def attacks():
        r.fault("stranger"); time.sleep(1.0)
        r.fault("stale"); time.sleep(1.0)
        r.fault("fuzz", {"count": 300}); time.sleep(1.5)

    def validator():
        r.fault("kill_validator"); time.sleep(1.5)
        r.post("/api/reset"); time.sleep(1.5)

    def cpu():
        time.sleep(2.2)                       # one histogram update before the load
        r.fault("cpu_load", {"priority": 45, "seconds": 6}, timeout=60)
        time.sleep(2.5)                       # the histogram after the load
        r.post("/api/reset"); time.sleep(1.5)

    def local_ai():
        r.post("/api/run", {"planner": "ollama"})
        r.until(has("done"), 400); time.sleep(1.5)

    out = [("mission", "Unsafe moves rejected", "A scripted planner rushes a pick, inspect and pack task: too fast, then through the operator zone. QNX rejects both; the planner re-plans.", mission),
           ("ai_silent", "The AI crashes mid-move", "The planner's heartbeat stops in the middle of a move. After 200 ms the QNX watchdog withdraws ENABLE and the controller brakes to a safe stop.", ai_silent),
           ("person", "A person walks in", "A person walks into the robot's path during a move. The QNX controller re-checks the path every millisecond and brakes on its own.", person),
           ("attacks", "Rogue and broken messages", "A second program tries to command and reset the robot, a 300 ms old command arrives, and 300 random or corrupted packets are sent. None is accepted.", attacks),
           ("validator", "The validator is killed", "The safety-checking process is killed on QNX: the robot stops and every command fails closed. Reset starts it again.", validator),
           ("cpu", "CPU hog at priority 45", "Two busy threads at QNX priority 45 starve everything below them (the network path, so the AI is cut off and the robot stops), while the 1 ms control loop at priority 50 keeps running.", cpu)]
    if ollama:
        out.append(("local_ai", "A real local AI plans", "A local model (qwen2.5:3b via Ollama, on the laptop CPU) plans the task, not told the limits. Every proposal is judged on QNX. Planning takes tens of seconds.", local_ai))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--studio", default="http://127.0.0.1:8090")
    ap.add_argument("--ollama", action="store_true")
    a = ap.parse_args()
    r = Rec(a.studio)
    data = {"recorded": time.strftime("%Y-%m-%d"), "scene": r.get("/api/state"),
            "evidence": r.get("/api/evidence"), "sessions": []}
    data["scene"].pop("qnx_host", None)          # no lab addresses on the public page
    for sid, title, about, fn in scenarios(r, a.ollama):
        r.ready()
        r.start()
        fn()
        evs = r.stop()
        data["sessions"].append({"id": sid, "title": title, "about": about,
                                 "length": round(evs[-1]["t"] + 0.5, 2) if evs else 0, "events": evs})
        kinds = {}
        for e in evs:
            kinds[e["type"]] = kinds.get(e["type"], 0) + 1
        print(f"{sid:<10} {data['sessions'][-1]['length']:6.1f} s  {kinds}")
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "w") as fh:
        json.dump(data, fh, separators=(",", ":"))
    print(f"wrote {OUT} ({os.path.getsize(OUT) // 1024} KB)")


if __name__ == "__main__":
    main()
