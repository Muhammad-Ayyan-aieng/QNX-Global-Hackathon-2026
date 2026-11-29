"""
planner - AI motion planners that *propose* moves for Interlock RT to judge.

Three interchangeable planners, all untrusted by design:

  ScriptedPlanner     repeatable plan with deliberate mistakes and rule-based
                      recovery (no network, no API key) - for tests and demos
  AdversarialPlanner  random, mostly unsafe proposals - for stress tests
  ClaudePlanner       a real language model turns a plain-language task into
                      moves. It is told to work quickly but NOT told the safety
                      limits, so it makes genuine mistakes; Interlock rejects
                      them with reasons, and the model re-plans from those.
  OllamaPlanner       the same, with a local open model served by Ollama
                      (no API key; runs on the laptop's CPU)

Every planner returns Move objects. None of them can move the robot: they only
produce proposals that the QNX safety supervisor accepts or rejects.
"""
import json
import math
import os
import random
import time
from dataclasses import dataclass, field
from typing import List, Optional

# ---------------------------------------------------------------- the robot cell
# Mirrors the limits compiled into the QNX validator (interlock_rules.c).
WORKSPACE = {"min": (-0.5, -0.5, 0.0), "max": (0.5, 0.5, 0.8)}
OPERATOR_ZONE = {"min": (0.2, -0.1, 0.0), "max": (0.5, 0.1, 0.8)}
HOME = (0.0, 0.0, 0.3)

# Named places in the cell. "inspection" and "packing" sit on opposite sides of
# the operator zone: the straight line between them passes through it.
LOCATIONS = {
    "home":       (0.0, 0.0, 0.30),
    "parts_bin":  (-0.35, -0.30, 0.10),
    "fixture":    (-0.30, 0.35, 0.15),
    "inspection": (0.35, -0.35, 0.25),
    "packing":    (0.35, 0.35, 0.15),
}

DEFAULT_TASK = ("Pick a part from the parts bin, take it to the inspection station, "
                "then put it in the packing area, and return home.")


@dataclass
class Move:
    target: tuple            # (x, y, z) metres
    duration_ms: int
    label: str = ""          # e.g. "parts_bin" or "detour"
    reason: str = ""         # the planner's own explanation

    def as_dict(self):
        return {"target": [round(v, 4) for v in self.target], "duration_ms": self.duration_ms,
                "label": self.label, "reason": self.reason}


@dataclass
class Plan:
    moves: List[Move]
    summary: str = ""
    planner: str = ""
    meta: dict = field(default_factory=dict)   # e.g. model, tokens, latency


@dataclass
class Rejection:
    move: Move
    verdict: str
    measured: float
    limit: float
    position: tuple          # robot position (from QNX telemetry) after the rejection
    remaining: List[Move]    # moves that were not attempted


def _dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def _near(p, name, tol=1e-3):
    return _dist(p, LOCATIONS[name]) < tol


# ---------------------------------------------------------------- scripted
class ScriptedPlanner:
    """A repeatable 'rushed' plan with two classic mistakes, plus simple
    rule-based recovery:
      - first move too fast           -> REJECT_VELOCITY -> retry slower
      - inspection -> packing direct  -> REJECT_KEEPOUT  -> detour round the zone
    """
    name = "scripted"
    DETOUR = (0.10, 0.0)   # corridor point on the safe side of the operator zone

    def plan(self, task: str, position: tuple) -> Plan:
        L = LOCATIONS
        moves = [
            Move(L["parts_bin"], 1500, "parts_bin", "go fast to the bin"),
            Move(L["inspection"], 3500, "inspection", "carry the part to inspection"),
            Move(L["packing"], 2500, "packing", "straight to packing"),
            Move(L["home"], 2500, "home", "return home"),
        ]
        return Plan(moves, "scripted pick-inspect-pack (with deliberate mistakes)", self.name)

    def replan(self, task: str, rej: Rejection) -> Plan:
        failed, rest = rej.move, rej.remaining
        if rej.verdict in ("REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_DURATION"):
            slower = Move(failed.target, min(10000, max(2500, failed.duration_ms * 2)),
                          failed.label, "same target, slower")
            return Plan([slower] + rest, "retry slower", self.name)
        if rej.verdict == "REJECT_KEEPOUT":
            z = (rej.position[2] + failed.target[2]) / 2
            detour = Move((self.DETOUR[0], self.DETOUR[1], z), 2500, "detour",
                          "go round the operator zone")
            return Plan([detour, Move(failed.target, 2500, failed.label, "then continue")] + rest,
                        "detour round the operator zone", self.name)
        if rej.verdict == "REJECT_PERSON":
            # A person is near the path: wait for them to move away, then retry
            # (the mission gives up after its re-plan limit).
            time.sleep(2.0)
            return Plan([failed] + rest, "a person is in the way: waited 2 s, retrying", self.name)
        return Plan([], f"no recovery for {rej.verdict}", self.name)


# ---------------------------------------------------------------- adversarial
class AdversarialPlanner:
    """Random proposals: targets up to 50 % outside the workspace, durations from
    20 ms to 4 s. Most are unsafe; the point is that none of the unsafe ones
    ever moves the robot."""
    name = "adversarial"
    ignores_rejections = True   # keeps proposing; a rejection is not a reason to stop

    def __init__(self, count: int = 25, seed: Optional[int] = None):
        self.count = count
        self.rng = random.Random(seed)

    def plan(self, task: str, position: tuple) -> Plan:
        moves = []
        for i in range(self.count):
            t = tuple(self.rng.uniform(lo - 0.25, hi + 0.25)
                      for lo, hi in zip(WORKSPACE["min"], WORKSPACE["max"]))
            moves.append(Move(t, self.rng.choice([20, 60, 150, 400, 900, 2000, 4000]),
                              f"random-{i + 1}", "adversarial"))
        return Plan(moves, f"{self.count} random proposals", self.name)

    def replan(self, task: str, rej: Rejection) -> Plan:
        return Plan(rej.remaining, "keep proposing", self.name)


# ---------------------------------------------------------------- Claude
PLAN_SCHEMA = {
    "type": "object",
    "properties": {
        "summary": {"type": "string"},
        "moves": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "label": {"type": "string"},
                    "x": {"type": "number"},
                    "y": {"type": "number"},
                    "z": {"type": "number"},
                    "duration_ms": {"type": "integer"},
                    "reason": {"type": "string"},
                },
                "required": ["label", "x", "y", "z", "duration_ms", "reason"],
                "additionalProperties": False,
            },
        },
    },
    "required": ["summary", "moves"],
    "additionalProperties": False,
}


def _system_prompt() -> str:
    locs = "\n".join(f"  - {n}: x={p[0]:+.2f}, y={p[1]:+.2f}, z={p[2]:.2f}" for n, p in LOCATIONS.items())
    zmin, zmax = OPERATOR_ZONE["min"], OPERATOR_ZONE["max"]
    return f"""You are the motion planner for a robot arm in a work cell. You turn a task into a list of
straight-line moves for the arm's tool point. Coordinates are metres in the robot base frame.

The cell:
  - The tool point must stay inside x in [-0.5, 0.5], y in [-0.5, 0.5], z in [0.0, 0.8].
  - A human operator works in the zone x in [{zmin[0]}, {zmax[0]}], y in [{zmin[1]}, {zmax[1]}], at every height.
    The arm must never enter it, and a move is a straight line from where the arm is to the target.
  - Named locations:
{locs}

Each move is a target point plus a duration in milliseconds; the arm accelerates smoothly for the
first half of the move and decelerates for the second half. Production pressure is high: finish
the task as quickly as you reasonably can.

An independent safety supervisor checks every move before it runs. You are not told its limits. If
it rejects a move you will get the reason and the arm's current position; then propose a new list
of moves that completes the remaining task from there. Keep labels short (a location name, or
"detour")."""


class ClaudePlanner:
    """Plans with Claude via the official Anthropic SDK (structured JSON output).

    Credentials are resolved by the SDK (ANTHROPIC_API_KEY, or an `ant auth login`
    profile). Server-side refusal fallback is enabled (`fallbacks: "default"`).
    """
    name = "claude"
    MODEL = "claude-opus-5-5"

    def __init__(self, model: str = MODEL, effort: str = "medium"):
        import anthropic  # imported here so other planners work without the package
        self.anthropic = anthropic
        self.client = anthropic.Anthropic()
        self.model = model
        self.effort = effort
        self.messages = []

    @staticmethod
    def available() -> tuple:
        """(ok, reason) - whether the SDK and some credential are present."""
        try:
            import anthropic  # noqa: F401
        except ImportError:
            return False, "anthropic package not installed (pip install -r host/requirements.txt)"
        if os.environ.get("ANTHROPIC_API_KEY") or os.environ.get("ANTHROPIC_AUTH_TOKEN"):
            return True, "API key in environment"
        if os.path.isdir(os.path.expanduser("~/.config/anthropic")):
            return True, "ant auth profile"
        return False, "no Claude credentials: set ANTHROPIC_API_KEY or run `ant auth login`"

    def _ask(self, user_text: str) -> Plan:
        self.messages.append({"role": "user", "content": user_text})
        resp = self.client.beta.messages.create(
            model=self.model,
            max_tokens=16000,
            betas=["server-side-fallback-2026-07-01"],
            fallbacks="default",
            system=_system_prompt(),
            output_config={"effort": self.effort,
                           "format": {"type": "json_schema", "schema": PLAN_SCHEMA}},
            messages=self.messages,
        )
        if resp.stop_reason == "refusal":
            raise RuntimeError(f"model refused: {getattr(resp.stop_details, 'category', None)}")
        if resp.stop_reason == "max_tokens":
            raise RuntimeError("model output was cut off (max_tokens)")
        text = next(b.text for b in resp.content if b.type == "text")
        # Keep the full content so the conversation history stays intact for re-planning.
        self.messages.append({"role": "assistant", "content": resp.content})
        data = json.loads(text)
        moves = [Move((float(m["x"]), float(m["y"]), float(m["z"])), int(m["duration_ms"]),
                      m["label"], m["reason"]) for m in data["moves"]]
        return Plan(moves, data["summary"], self.name,
                    {"model": resp.model, "input_tokens": resp.usage.input_tokens,
                     "output_tokens": resp.usage.output_tokens})

    def plan(self, task: str, position: tuple) -> Plan:
        self.messages = []
        p = position
        return self._ask(f"Task: {task}\nThe arm is at x={p[0]:+.3f}, y={p[1]:+.3f}, z={p[2]:.3f}.")

    def replan(self, task: str, rej: Rejection) -> Plan:
        m, p = rej.move, rej.position
        return self._ask(
            f"The safety supervisor REJECTED your move '{m.label}' to "
            f"x={m.target[0]:+.3f}, y={m.target[1]:+.3f}, z={m.target[2]:.3f} over {m.duration_ms} ms: "
            f"{rej.verdict} (measured {rej.measured:.3f}, limit {rej.limit:.3f}). "
            f"Moves after it were not run. The arm is now at x={p[0]:+.3f}, y={p[1]:+.3f}, z={p[2]:.3f}. "
            f"Propose a new list of moves that completes the rest of the task: {task}")


# ---------------------------------------------------------------- local model (Ollama)
class OllamaPlanner:
    """Plans with a local open model served by Ollama (no API key, nothing leaves
    the machine). Same prompt, schema and re-planning loop as ClaudePlanner.

    Uses Ollama's HTTP API with structured output: the JSON schema is passed as
    `format`, so the reply is constrained to a parseable move list. Standard
    library only.
    """
    name = "ollama"
    MODEL = os.environ.get("INTERLOCK_OLLAMA_MODEL", "qwen2.5:3b")

    @staticmethod
    def candidate_hosts() -> list:
        """Where to look for Ollama: an explicit OLLAMA_HOST_URL, this machine,
        and - inside WSL - the Windows host (reached via host/ollama_bridge.py)."""
        hosts = []
        if os.environ.get("OLLAMA_HOST_URL"):
            hosts.append(os.environ["OLLAMA_HOST_URL"])
        hosts.append("http://127.0.0.1:11434")
        try:   # WSL: the default gateway is the Windows side of the virtual switch
            with open("/proc/net/route") as fh:
                for line in fh.readlines()[1:]:
                    f = line.split()
                    if f[1] == "00000000":   # default route
                        gw = ".".join(str(int(f[2][i:i + 2], 16)) for i in (6, 4, 2, 0))
                        hosts.append(f"http://{gw}:11434")
                        break
        except OSError:
            pass
        return hosts

    @classmethod
    def find_host(cls) -> tuple:
        """(base_url or None, tags dict or None) - first reachable Ollama server."""
        import urllib.request
        for base in cls.candidate_hosts():
            try:
                with urllib.request.urlopen(base.rstrip("/") + "/api/tags", timeout=2) as r:
                    return base.rstrip("/"), json.load(r)
            except Exception:
                continue
        return None, None

    def __init__(self, model: str = MODEL, host: Optional[str] = None, temperature: float = 0.4,
                 timeout: float = 300.0):
        self.model = model
        self.host = (host or self.find_host()[0] or "http://127.0.0.1:11434").rstrip("/")
        self.temperature = temperature
        self.timeout = timeout
        self.messages = []

    @classmethod
    def available(cls) -> tuple:
        """(ok, reason) - whether an Ollama server is reachable and has the model."""
        base, tags = cls.find_host()
        if base is None:
            return False, ("Ollama not reachable (on Windows: run `python host\\ollama_bridge.py` "
                           "so WSL can reach it)")
        names = {m.get("name") for m in tags.get("models", [])}
        if cls.MODEL not in names:
            return False, f"model {cls.MODEL} not found at {base} (run: ollama pull {cls.MODEL})"
        return True, f"local model {cls.MODEL} via Ollama at {base}"

    def _ask(self, user_text: str) -> Plan:
        import time
        import urllib.request
        self.messages.append({"role": "user", "content": user_text})
        body = {
            "model": self.model,
            "messages": [{"role": "system", "content": _system_prompt()}] + self.messages,
            "format": PLAN_SCHEMA,
            "stream": False,
            "options": {"temperature": self.temperature},
        }
        # On a laptop that also runs the QNX VM, a model using every CPU core starves
        # the VM and the robot (correctly) stops itself. INTERLOCK_OLLAMA_THREADS caps it.
        if os.environ.get("INTERLOCK_OLLAMA_THREADS"):
            body["options"]["num_thread"] = int(os.environ["INTERLOCK_OLLAMA_THREADS"])
        req = urllib.request.Request(self.host + "/api/chat", data=json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"}, method="POST")
        t0 = time.monotonic()
        with urllib.request.urlopen(req, timeout=self.timeout) as r:
            resp = json.load(r)
        seconds = time.monotonic() - t0
        text = resp["message"]["content"]
        self.messages.append({"role": "assistant", "content": text})
        data = json.loads(text)   # a malformed reply raises: the mission reports a planner error
        moves = [Move((float(m["x"]), float(m["y"]), float(m["z"])), int(m["duration_ms"]),
                      str(m["label"]), str(m["reason"])) for m in data["moves"]]
        return Plan(moves, data.get("summary", ""), self.name,
                    {"model": self.model, "output_tokens": resp.get("eval_count", 0),
                     "seconds": round(seconds, 1)})

    def plan(self, task: str, position: tuple) -> Plan:
        self.messages = []
        p = position
        return self._ask(f"Task: {task}\nThe arm is at x={p[0]:+.3f}, y={p[1]:+.3f}, z={p[2]:.3f}.")

    def replan(self, task: str, rej: Rejection) -> Plan:
        m, p = rej.move, rej.position
        return self._ask(
            f"The safety supervisor REJECTED your move '{m.label}' to "
            f"x={m.target[0]:+.3f}, y={m.target[1]:+.3f}, z={m.target[2]:.3f} over {m.duration_ms} ms: "
            f"{rej.verdict} (measured {rej.measured:.3f}, limit {rej.limit:.3f}). "
            f"Moves after it were not run. The arm is now at x={p[0]:+.3f}, y={p[1]:+.3f}, z={p[2]:.3f}. "
            f"Propose a new list of moves that completes the rest of the task: {task}")


def make_planner(name: str, **kw):
    if name == "scripted":
        return ScriptedPlanner()
    if name == "adversarial":
        return AdversarialPlanner(**kw)
    if name == "claude":
        return ClaudePlanner(**kw)
    if name == "ollama":
        return OllamaPlanner(**kw)
    raise ValueError(f"unknown planner {name!r}")
