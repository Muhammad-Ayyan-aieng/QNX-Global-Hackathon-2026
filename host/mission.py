"""
mission - runs a task end to end: planner proposes, Interlock RT on QNX decides,
the QNX controller moves the (simulated) robot, telemetry reports what happened.

The mission never assumes a move happened because it was proposed or accepted:
it waits for QNX telemetry to show the robot arriving, and aborts if the robot
brakes or stops (safe state).
"""
import math
import threading
import time
from typing import Callable, Optional

from interlock_proto import Heartbeat, Session, TelemetryClient
from planner import Move, Plan, Rejection  # noqa: F401  (Move used in wire_encodable)

# Verdicts after which the mission stops instead of re-planning: the system is
# in (or entering) its safe state, and only a human-requested RESET continues.
STOP_VERDICTS = {"REJECT_SAFE_STATE", "REJECT_UNAVAILABLE", "REJECT_SESSION"}


def _dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


FLOAT32_MAX = 3.4028234663852886e38
UINT32_MAX = 0xFFFFFFFF


def wire_encodable(move: Move):
    """Make a proposal representable on the wire WITHOUT judging it.

    An AI can propose values the protocol cannot carry (a negative or huge
    duration, a coordinate beyond float32). Rather than crash or silently
    "fix" the proposal on the host, map each such value to the nearest
    representable one that is still invalid - duration to 0 or UINT32_MAX,
    coordinate to +/-infinity - and let Interlock on QNX reject it
    (REJECT_DURATION / REJECT_MALFORMED). Judging stays on QNX.
    Returns (target, duration_ms, note-or-empty)."""
    notes = []
    d = move.duration_ms
    if not isinstance(d, int) or d < 0 or d > UINT32_MAX:
        enc = 0 if (not isinstance(d, int) or d < 0) else UINT32_MAX
        notes.append(f"duration {d} not representable, sent as {enc}")
        d = enc
    target = []
    for v in move.target:
        if isinstance(v, float) and math.isnan(v):
            target.append(v)                      # NaN is representable: QNX rejects it
        elif abs(v) > FLOAT32_MAX:
            enc = math.copysign(math.inf, v)
            notes.append(f"coordinate {v} beyond float32, sent as {enc}")
            target.append(enc)
        else:
            target.append(v)
    return tuple(target), d, "; ".join(notes)


class Mission:
    def __init__(self, host: str, telemetry: TelemetryClient, heartbeat: Heartbeat,
                 emit: Callable[[str, dict], None] = lambda kind, data: None,
                 max_replans: int = 4):
        # One planner session shared by commands and heartbeats (protocol v3).
        # Reuse the heartbeat's session so consecutive missions keep ownership.
        self.session = heartbeat.session or Session(host)
        heartbeat.bind(self.session)
        self.telemetry = telemetry
        self.heartbeat = heartbeat
        self.emit = emit
        self.max_replans = max_replans
        self.cancel = threading.Event()
        self.approved_targets = []   # every target Interlock accepted (for invariant checks)

    # -------------------------------------------------------------- helpers
    def _position(self) -> tuple:
        f = self.telemetry.latest
        return f.position if f else (0.0, 0.0, 0.3)

    def ensure_ready(self) -> bool:
        """Heartbeats on, then RESET if the robot is not in NORMAL mode."""
        self.heartbeat.start()
        f = self.telemetry.wait_for(lambda f: True, 2.0)
        if f is None:
            self.emit("error", {"text": "no telemetry from QNX (is interlock_telemetry running?)"})
            return False
        if f.mode == "NORMAL":
            if self.session.session_id:
                return True
            # Running, but not for us: another planner session owns the robot.
            self.emit("error", {"text": "the robot is owned by another planner session; "
                                        "it must stop (or be stopped) before this planner can reset it"})
            return False
        time.sleep(0.3)   # let the watchdog see fresh heartbeats
        t_reset = time.monotonic()
        r = self.session.reset()
        self.emit("reset", {"verdict": r.verdict if r else "TIMEOUT", "mode": r.mode if r else "?",
                            "session_opened": bool(r and r.session)})
        if not (r and r.verdict == "ACCEPT"):
            return False
        # Telemetry arrives every 20 ms: wait for a frame that post-dates the reset.
        return self.telemetry.wait_for(lambda f: f.received > t_reset and f.mode == "NORMAL", 1.0) is not None

    def _wait_arrival(self, move: Move, t_accept: float) -> str:
        """Wait for QNX telemetry to show the move finished. Returns 'arrived',
        'stopped' (braking / safe state), 'cancelled' or 'timeout'.

        Only frames that arrived after the move was accepted AND already show
        this move's segment are trusted; an older frame may predate it."""
        deadline = time.monotonic() + move.duration_ms / 1000.0 + 3.0
        while time.monotonic() < deadline and not self.cancel.is_set():
            f = self.telemetry.latest
            if f is not None and f.received > t_accept and _dist(f.segment_end, move.target) < 1e-3:
                if f.mode in ("BRAKING", "SAFE_STOP"):
                    return "stopped"
                if not f.moving and _dist(f.position, move.target) < 1e-3:
                    return "arrived"
            time.sleep(0.01)
        return "cancelled" if self.cancel.is_set() else "timeout"

    def _ask_planner(self, fn, *args) -> Optional[Plan]:
        """Run a planner call (a local model can take minutes) so that Stop takes
        effect at once. Returns None if cancelled; the abandoned call finishes in
        the background and its answer is discarded, so nothing it plans can move
        the robot."""
        box = {}

        def work():
            try:
                box["plan"] = fn(*args)
            except Exception as e:   # re-raised in the mission thread
                box["error"] = e

        worker = threading.Thread(target=work, daemon=True)
        worker.start()
        while worker.is_alive():
            if self.cancel.wait(0.1):
                return None
        if "error" in box:
            raise box["error"]
        return box["plan"]

    # -------------------------------------------------------------- main loop
    def run(self, planner, task: str) -> dict:
        t0 = time.monotonic()
        stats = {"proposed": 0, "accepted": 0, "rejected": 0, "replans": 0, "result": "?"}
        self.emit("task", {"task": task, "planner": planner.name})
        if not self.ensure_ready():
            stats["result"] = "not ready"
            self.emit("done", stats)
            return stats

        try:
            plan = self._ask_planner(planner.plan, task, self._position())
        except Exception as e:  # planner (e.g. network / model) failure: nothing moves
            stats["result"] = f"planner error: {e}"
            self.emit("error", {"text": stats["result"]})
            self.emit("done", stats)
            return stats
        if plan is None:
            stats["result"] = "cancelled while the planner was thinking"
            stats["seconds"] = round(time.monotonic() - t0, 1)
            self.emit("done", stats)
            return stats
        self.emit("plan", {"summary": plan.summary, "moves": [m.as_dict() for m in plan.moves],
                           "meta": plan.meta, "replan": False})

        # Planning can take a long time (a local model on a busy CPU: over a minute).
        # The robot may have stopped meanwhile, ending the session: check again.
        if not self.ensure_ready():
            stats["result"] = "not ready after planning"
            self.emit("done", stats)
            return stats

        queue = list(plan.moves)
        while queue and not self.cancel.is_set():
            move = queue.pop(0)
            start = self._position()
            wire_target, wire_ms, adjusted = wire_encodable(move)
            t_sent = time.monotonic()
            r = self.session.move(*wire_target, wire_ms)
            stats["proposed"] += 1
            decision = {"move": move.as_dict(), "from": [round(v, 4) for v in start],
                        "verdict": r.verdict if r else "TIMEOUT",
                        "measured": r.measured if r else 0.0, "limit": r.limit if r else 0.0,
                        "validate_ns": r.validate_ns if r else 0, "mode": r.mode if r else "?"}
            if adjusted:
                decision["encoding_note"] = adjusted
            self.emit("decision", decision)

            if r is not None and r.verdict == "ACCEPT":
                stats["accepted"] += 1
                self.approved_targets.append(move.target)
                outcome = self._wait_arrival(move, t_sent)
                self.emit("arrival", {"label": move.label, "outcome": outcome,
                                      "position": [round(v, 4) for v in self._position()]})
                if outcome != "arrived":
                    stats["result"] = f"stopped: robot {outcome}"
                    break
                continue

            stats["rejected"] += 1
            if r is None or r.verdict in STOP_VERDICTS:
                stats["result"] = f"stopped: {decision['verdict']}"
                break
            if stats["replans"] >= self.max_replans:
                stats["result"] = "gave up: too many rejections"
                break
            rej = Rejection(move, r.verdict, r.measured, r.limit, self._position(), queue)
            try:
                plan = self._ask_planner(planner.replan, task, rej)
            except Exception as e:
                stats["result"] = f"planner error: {e}"
                self.emit("error", {"text": stats["result"]})
                break
            if plan is None:
                stats["result"] = "cancelled while the planner was re-planning"
                break
            stats["replans"] += 1
            if not plan.moves:
                if getattr(planner, "ignores_rejections", False):
                    stats["result"] = "completed"
                else:
                    stats["result"] = f"gave up: {plan.summary or 'planner has no recovery'}"
                break
            queue = list(plan.moves)
            self.emit("plan", {"summary": plan.summary, "moves": [m.as_dict() for m in plan.moves],
                               "meta": plan.meta, "replan": True})
        else:
            stats["result"] = "cancelled" if self.cancel.is_set() else "completed"

        stats["seconds"] = round(time.monotonic() - t0, 1)
        self.emit("done", stats)
        return stats
