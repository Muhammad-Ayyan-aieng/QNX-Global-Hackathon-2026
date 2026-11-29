#!/usr/bin/env python3
"""
Interlock Studio - the robot simulator and control panel, in the browser.

    python3 host/studio.py <qnx-ip> [--port 8080] [--bind 127.0.0.1]
    then open http://localhost:8080 (works from the Windows browser with WSL2)

The page draws the robot ONLY from QNX telemetry (interlock_telemetry, 50 Hz):
what the QNX controller is really doing, never what the AI asked for. Planner
proposals and Interlock's verdicts are drawn on top, so you can see a rejected
move as a red line the robot never follows.

Standard library only (http.server + Server-Sent Events). The Claude planner
mode additionally needs the `anthropic` package and credentials.
"""
import argparse
import json
import os
import queue
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from interlock_proto import Heartbeat, PresenceSensor, Session, TelemetryClient
from mission import Mission
from planner import (DEFAULT_TASK, HOME, LOCATIONS, OPERATOR_ZONE, WORKSPACE, ClaudePlanner,
                     OllamaPlanner, make_planner)
from studio_faults import FaultInjector, QnxStats, load_evidence

WEB_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "web")


class Hub:
    """Fan-out of JSON events to every open browser (Server-Sent Events)."""

    def __init__(self):
        self.clients = []
        self.lock = threading.Lock()

    def subscribe(self) -> queue.Queue:
        q = queue.Queue(maxsize=500)
        with self.lock:
            self.clients.append(q)
        return q

    def unsubscribe(self, q):
        with self.lock:
            if q in self.clients:
                self.clients.remove(q)

    def publish(self, event: dict):
        data = json.dumps(event)
        with self.lock:
            for q in list(self.clients):
                try:
                    q.put_nowait(data)
                except queue.Full:
                    pass   # a stalled browser must never slow anything else down


class Studio:
    def __init__(self, qnx_host: str):
        self.qnx_host = qnx_host
        self.hub = Hub()
        self.heartbeat = Heartbeat(qnx_host)
        self.session = Session(qnx_host)
        self.heartbeat.bind(self.session)   # one planner session for commands and heartbeats
        self.mission = None
        self.mission_thread = None
        self._last_tel = 0.0
        self.telemetry = TelemetryClient(qnx_host, on_frame=self._on_frame)
        self.telemetry.start()
        self.sensor = PresenceSensor(qnx_host)               # M7: simulated person scanner, 20 Hz
        self.sensor.start()                                  # reports "area clear" until a person is placed
        self.faults = FaultInjector(self)                    # M4 faults, live (M5)
        self.qnxstats = QnxStats(qnx_host, self.hub.publish)  # loop histogram from QNX
        # Studio is the planner, so it is alive from the start. QNX still powers up in
        # SAFE_STOP and moves only after an explicit Reset.
        self.heartbeat.start()

    # ---------------------------------------------------------------- events
    def _on_frame(self, f):
        now = time.monotonic()
        if now - self._last_tel < 0.04:          # 25 Hz to the browser is plenty
            return
        self._last_tel = now
        self.hub.publish({"type": "telemetry", "seq": f.seq, "mode": f.mode, "fault": f.fault,
                          "position": f.position, "speed": f.speed, "moving": f.moving,
                          "braking": f.braking, "segment_start": f.segment_start,
                          "segment_end": f.segment_end, "moves": f.moves_executed,
                          "period_max_us": f.period_max_us, "overruns": f.overruns,
                          "person": f.person, "separation": f.separation_m,   # QNX's view (M7)
                          "heartbeat": self.heartbeat_on()})

    def emit(self, kind: str, data: dict):
        self.hub.publish({"type": kind, **data})

    # ---------------------------------------------------------------- state
    def heartbeat_on(self) -> bool:
        t = self.heartbeat._thread
        return bool(t and t.is_alive())

    def running(self) -> bool:
        return bool(self.mission_thread and self.mission_thread.is_alive())

    def state(self) -> dict:
        ok, why = ClaudePlanner.available()
        ook, owhy = OllamaPlanner.available()
        return {
            "qnx_host": self.qnx_host,
            "workspace": WORKSPACE, "operator_zone": OPERATOR_ZONE, "home": HOME,
            "locations": LOCATIONS, "default_task": DEFAULT_TASK,
            "planners": {"ollama": {"available": ook, "note": owhy},
                         "claude": {"available": ok, "note": why},
                         "scripted": {"available": True, "note": "repeatable, no network; waits for a person to step away"},
                         "adversarial": {"available": True, "note": "random unsafe proposals"}},
            "heartbeat": self.heartbeat_on(), "running": self.running(),
        }

    # ---------------------------------------------------------------- actions
    def run(self, task: str, planner_name: str) -> dict:
        if self.running():
            return {"ok": False, "error": "a mission is already running"}
        try:
            planner = make_planner(planner_name)
        except Exception as e:
            return {"ok": False, "error": str(e)}
        replans = 1000 if planner_name == "adversarial" else 4
        self.mission = Mission(self.qnx_host, self.telemetry, self.heartbeat, self.emit, max_replans=replans)
        self.mission_thread = threading.Thread(target=self.mission.run, args=(planner, task), daemon=True)
        self.mission_thread.start()
        return {"ok": True}

    def stop(self) -> dict:
        if self.mission:
            self.mission.cancel.set()
        return {"ok": True}

    def set_heartbeat(self, on: bool) -> dict:
        if on:
            self.heartbeat.start()
        else:
            self.heartbeat.stop()
        self.emit("log", {"text": "AI heartbeat " + ("started" if on else "STOPPED (simulated AI crash)")})
        return {"ok": True, "heartbeat": self.heartbeat_on()}

    def place_person(self, zone) -> dict:
        """Move the simulated person (zone = [x0, y0, x1, y1]) or clear the area (None)."""
        if zone is not None:
            try:
                x0, y0, x1, y1 = (float(v) for v in zone)
            except (TypeError, ValueError):
                return {"ok": False, "error": "zone must be [x_min, y_min, x_max, y_max]"}
            zone = (min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1))
        self.sensor.set(zone)
        r = self.sensor.report_once()          # do not wait for the next 50 ms period
        return {"ok": bool(r and r.verdict == "PRESENCE_ACK"), "verdict": r.verdict if r else "TIMEOUT"}

    def reset(self) -> dict:
        r = self.session.reset()
        if r and r.verdict == "REJECT_UNAVAILABLE":
            # The validator is down (e.g. after the "Kill validator" fault): start it again on
            # QNX and retry until it has registered and the watchdog sees it alive.
            self.emit("log", {"text": "the validator is not running: starting it again on QNX…"})
            self.faults.restart_validator()
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                time.sleep(0.4)
                r = self.session.reset()
                if r and r.verdict != "REJECT_UNAVAILABLE":
                    break
        out = {"verdict": r.verdict if r else "TIMEOUT", "mode": r.mode if r else "?",
               "fault": r.fault if r else "?"}
        self.emit("reset", out)
        return {"ok": bool(r and r.verdict == "ACCEPT"), **out}


def make_handler(studio: Studio):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):   # keep the terminal quiet
            pass

        def _json(self, obj, code=200):
            body = json.dumps(obj).encode()
            try:
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass   # the browser went away; nothing to do

        def _body(self) -> dict:
            n = int(self.headers.get("Content-Length") or 0)
            if n <= 0 or n > 10000:
                return {}
            try:
                return json.loads(self.rfile.read(n) or b"{}")
            except json.JSONDecodeError:
                return {}

        def do_GET(self):
            if self.path in ("/", "/index.html"):
                with open(os.path.join(WEB_DIR, "index.html"), "rb") as fh:
                    body = fh.read()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif self.path == "/api/state":
                self._json(studio.state())
            elif self.path == "/api/evidence":
                self._json(load_evidence())
            elif self.path == "/events":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                q = studio.hub.subscribe()
                try:
                    while True:
                        try:
                            data = q.get(timeout=15)
                            self.wfile.write(f"data: {data}\n\n".encode())
                        except queue.Empty:
                            self.wfile.write(b": keep-alive\n\n")
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError):
                    pass
                finally:
                    studio.hub.unsubscribe(q)
            else:
                self.send_error(404)

        def do_POST(self):
            body = self._body()
            if self.path == "/api/run":
                task = str(body.get("task") or DEFAULT_TASK)[:2000]
                self._json(studio.run(task, str(body.get("planner") or "scripted")))
            elif self.path == "/api/stop":
                self._json(studio.stop())
            elif self.path == "/api/heartbeat":
                self._json(studio.set_heartbeat(bool(body.get("on"))))
            elif self.path == "/api/reset":
                self._json(studio.reset())
            elif self.path == "/api/fault":
                self._json(studio.faults.run(str(body.get("kind", "")), body.get("params") or {}))
            elif self.path == "/api/person":
                self._json(studio.place_person(body.get("zone")))
            else:
                self.send_error(404)

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("qnx_host", help="IP address of the QNX target")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1", help="address to listen on (default: local only)")
    args = ap.parse_args()

    studio = Studio(args.qnx_host)
    server = ThreadingHTTPServer((args.bind, args.port), make_handler(studio))
    server.daemon_threads = True
    print(f"Interlock Studio: http://localhost:{args.port}  (QNX target {args.qnx_host})")
    for name, cls in (("Ollama", OllamaPlanner), ("Claude", ClaudePlanner)):
        ok, why = cls.available()
        print(f"{name} planner: {'available' if ok else 'unavailable'} ({why})")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
