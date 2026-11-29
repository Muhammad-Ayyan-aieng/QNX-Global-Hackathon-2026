"""
interlock_proto - host-side implementation of the Interlock RT wire protocol (v2).

Mirrors qnx/include/interlock_protocol.h byte for byte. See docs/protocol.md.
"""
import socket
import struct
import threading
import time
import zlib
from dataclasses import dataclass
from typing import Optional

MAGIC = 0x4B434C49
VERSION = 3
PORT = 5555
TELEMETRY_PORT = 5556

MSG_COMMAND, MSG_HEARTBEAT, MSG_RESET, MSG_STATUS, MSG_TELEMETRY, MSG_SUBSCRIBE = 1, 2, 3, 4, 5, 6
MSG_PRESENCE = 7                       # M7: person sensor

CMD_FMT = "<IHHIIQ3fII"                # 44 bytes (v3: + session)
CTRL_FMT = "<IHHIIQI"                  # 28 bytes (v3: + session)
REPLY_FMT = "<IHHIffIHHII"             # 36 bytes (v3: + session)
TELEMETRY_FMT = "<IHHIQHH3ffBBH3f3fIII5fI"  # 104 bytes (M7: + person zone, separation)
PRESENCE_FMT = "<IHHIIQ4fI"             # 44 bytes (M7)

VERDICTS = [
    "ACCEPT", "REJECT_MALFORMED", "REJECT_CRC", "REJECT_SEQUENCE",
    "REJECT_DURATION", "REJECT_WORKSPACE", "REJECT_KEEPOUT",
    "REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_UNAVAILABLE",
    "REJECT_STALE", "REJECT_BUSY", "REJECT_SAFE_STATE",
    "HEARTBEAT_ACK", "STATUS_ACK", "REJECT_SESSION",
    "REJECT_PERSON", "PRESENCE_ACK",
]
MODES = {0: "NORMAL", 1: "BRAKING", 2: "SAFE_STOP", 0xFFFF: "UNKNOWN"}
FAULTS = {0: "NONE", 1: "STARTUP", 2: "ENABLE_TIMEOUT", 3: "HEARTBEAT_LOST",
          4: "VALIDATOR_DOWN", 5: "PERSON_IN_PATH", 0xFFFF: "UNKNOWN"}


def now_us() -> int:
    return time.monotonic_ns() // 1000


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def initial_seq() -> int:
    """Starting sequence number for a new session or heartbeat stream.

    Interlock rejects any sequence number not above the last one it accepted
    (replay protection), so a new session must continue *above* any earlier
    one. Wall-clock milliseconds do that without shared state (a session would
    need to send more than one message per millisecond to catch up). Wraps
    every ~24.8 days; restarting the validator resets its counters."""
    return (time.time_ns() // 1_000_000) & 0x7FFFFFFF


def pack_cmd(seq, x, y, z, duration_ms, sent_us=None, corrupt_crc=False, truncate=0,
             session=0) -> bytes:
    sent = now_us() if sent_us is None else sent_us
    body = struct.pack(CMD_FMT[:-1], MAGIC, VERSION, MSG_COMMAND, seq, session, sent, x, y, z, duration_ms)
    pkt = body + struct.pack("<I", crc32(body) ^ (1 if corrupt_crc else 0))
    return pkt[:-truncate] if truncate else pkt


def pack_ctrl(msg_type, seq, sent_us=None, session=0) -> bytes:
    sent = now_us() if sent_us is None else sent_us
    body = struct.pack(CTRL_FMT[:-1], MAGIC, VERSION, msg_type, seq, session, sent)
    return body + struct.pack("<I", crc32(body))


def pack_presence(seq, present, zone=(0.0, 0.0, 0.0, 0.0), sent_us=None) -> bytes:
    """Person-sensor report (M7). zone = (x_min, y_min, x_max, y_max) in metres."""
    sent = now_us() if sent_us is None else sent_us
    body = struct.pack(PRESENCE_FMT[:-1], MAGIC, VERSION, MSG_PRESENCE, seq, 1 if present else 0, sent, *zone)
    return body + struct.pack("<I", crc32(body))


@dataclass
class Reply:
    verdict: str
    seq: int
    measured: float
    limit: float
    validate_ns: int
    mode: str
    fault: str
    session: int = 0    # non-zero only in the reply to the RESET that opened a session

    @staticmethod
    def parse(data: bytes) -> "Reply":
        if len(data) != struct.calcsize(REPLY_FMT):
            raise ValueError(f"bad reply length {len(data)}")
        magic, ver, verdict, seq, measured, limit, ns, mode, fault, session, crc = struct.unpack(REPLY_FMT, data)
        if magic != MAGIC or ver != VERSION or crc != crc32(data[:-4]):
            raise ValueError("reply failed integrity check")
        name = VERDICTS[verdict] if verdict < len(VERDICTS) else f"UNKNOWN({verdict})"
        return Reply(name, seq, measured, limit, ns, MODES.get(mode, str(mode)),
                     FAULTS.get(fault, str(fault)), session)


@dataclass
class Telemetry:
    seq: int
    qnx_time_us: int
    mode: str
    fault: str
    position: tuple
    speed: float
    moving: bool
    braking: bool
    segment_start: tuple
    segment_end: tuple
    moves_executed: int
    period_max_us: int
    overruns: int
    received: float  # host time.monotonic() when it arrived
    person: Optional[tuple] = None   # (x_min, y_min, x_max, y_max) the controller tracks, or None
    separation_m: float = 0.0        # protective separation distance at the current speed

    @staticmethod
    def parse(data: bytes) -> "Telemetry":
        if len(data) != struct.calcsize(TELEMETRY_FMT):
            raise ValueError(f"bad telemetry length {len(data)}")
        f = struct.unpack(TELEMETRY_FMT, data)
        magic, ver, typ, seq, t_us, mode, fault = f[0:7]
        if magic != MAGIC or ver != VERSION or typ != MSG_TELEMETRY or f[-1] != crc32(data[:-4]):
            raise ValueError("telemetry failed integrity check")
        return Telemetry(
            seq=seq, qnx_time_us=t_us,
            mode=MODES.get(mode, str(mode)), fault=FAULTS.get(fault, str(fault)),
            position=tuple(f[7:10]), speed=f[10], moving=bool(f[11]), braking=bool(f[12]),
            segment_start=tuple(f[14:17]), segment_end=tuple(f[17:20]),
            moves_executed=f[20], period_max_us=f[21], overruns=f[22],
            received=time.monotonic(),
            person=(f[23], f[24], f[25], f[26]) if f[13] else None, separation_m=f[27],
        )


class TelemetryClient:
    """Subscribes to the QNX telemetry stream and keeps the latest frame.

    The robot's position shown anywhere on the host comes from here: what the
    QNX controller reports, never what a planner asked for."""

    def __init__(self, host: str, port: int = TELEMETRY_PORT, on_frame=None):
        self.addr = (host, port)
        self.on_frame = on_frame
        self.latest: Optional[Telemetry] = None
        self.frames = 0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(0.2)
        self._run = threading.Event()
        self._thread: Optional[threading.Thread] = None

    def start(self):
        self._run.set()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self):
        self._run.clear()
        if self._thread:
            self._thread.join()

    def _loop(self):
        last_sub = 0.0
        while self._run.is_set():
            if time.monotonic() - last_sub > 2.0:           # renew well within the 10 s TTL
                self.sock.sendto(pack_ctrl(MSG_SUBSCRIBE, 0), self.addr)
                last_sub = time.monotonic()
            try:
                data, _ = self.sock.recvfrom(256)
                frame = Telemetry.parse(data)
            except (socket.timeout, ValueError):
                continue
            self.latest = frame
            self.frames += 1
            if self.on_frame:
                self.on_frame(frame)

    def wait_for(self, predicate, timeout: float) -> Optional[Telemetry]:
        """Wait until a telemetry frame satisfies predicate; return it (or None)."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            f = self.latest
            if f is not None and predicate(f):
                return f
            time.sleep(0.01)
        return None


class Link:
    """One UDP socket = one request/reply at a time."""

    def __init__(self, host: str, port: int = PORT, timeout: float = 1.0):
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.timeout = timeout
        self.sock.settimeout(timeout)
        self.lock = threading.Lock()

    def request(self, pkt: bytes) -> Optional[Reply]:
        """Send one message and return ITS reply (or None on timeout).

        A reply that arrives after its request timed out would otherwise be
        mistaken for the reply to the next request. Every reply echoes the
        request's sequence number (or 0 if the request could not be parsed),
        so replies for any other sequence number are stale and discarded."""
        want = struct.unpack_from("<I", pkt, 8)[0] if len(pkt) >= 12 else 0
        with self.lock:
            self.sock.sendto(pkt, self.addr)
            deadline = time.monotonic() + self.sock.gettimeout()
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return None
                self.sock.settimeout(remaining)
                try:
                    data, _ = self.sock.recvfrom(64)
                except socket.timeout:
                    return None
                finally:
                    self.sock.settimeout(self.timeout)
                try:
                    reply = Reply.parse(data)
                except ValueError:
                    continue
                if reply.seq in (want, 0):
                    return reply
                # else: stale reply to an earlier request - ignore it


class Heartbeat:
    """Sends planner heartbeats on its own socket every `period` seconds.

    Protocol v3: heartbeats carry the planner's session ID. Bind the heartbeat
    to a Session (bind()) so it always uses that session's current ID - 0 before
    a session exists. If Interlock answers REJECT_SESSION (the session ended,
    e.g. after a safe stop), the session ID is dropped so that pre-session
    heartbeats (ID 0) let the next RESET succeed."""

    def __init__(self, host: str, port: int = PORT, period: float = 0.05):
        self.link = Link(host, port, timeout=0.5)
        self.period = period
        self.seq = initial_seq()
        self.session: Optional["Session"] = None
        self.last_sent = 0.0
        self.last_reply: Optional[Reply] = None
        self.sent = 0       # heartbeats sent
        self.acked = 0      # heartbeats answered with HEARTBEAT_ACK
        self._run = threading.Event()
        self._thread: Optional[threading.Thread] = None

    def bind(self, session: "Session"):
        self.session = session

    def start(self):
        if self._thread and self._thread.is_alive():
            return
        self._run.set()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> float:
        """Stop sending. Returns the host time of the last heartbeat sent."""
        self._run.clear()
        if self._thread:
            self._thread.join()
        return self.last_sent

    def _loop(self):
        nxt = time.monotonic()
        while self._run.is_set():
            self.seq += 1
            self.last_sent = time.monotonic()
            self.sent += 1
            sid = self.session.session_id if self.session else 0
            self.last_reply = self.link.request(pack_ctrl(MSG_HEARTBEAT, self.seq, session=sid))
            if self.last_reply is not None:
                if self.last_reply.verdict == "HEARTBEAT_ACK":
                    self.acked += 1
                elif self.last_reply.verdict == "REJECT_SESSION" and self.session and sid != 0:
                    self.session.end_session(sid)   # session over: fall back to ID 0
            nxt += self.period
            time.sleep(max(0.0, nxt - time.monotonic()))


class Session:
    """A planner session: commands, reset and status over one link.

    Protocol v3: an accepted RESET while the robot is stopped returns a new
    session ID; every later command, heartbeat and RESET carries it. Strangers
    (or this planner after its session ended) get REJECT_SESSION."""

    def __init__(self, host: str, port: int = PORT):
        self.link = Link(host, port)
        self.status_link = Link(host, port, timeout=0.5)
        self.seq = initial_seq()
        self.session_id = 0
        self._lock = threading.Lock()

    def next_seq(self) -> int:
        self.seq += 1
        return self.seq

    def end_session(self, sid: Optional[int] = None):
        """Forget the session ID (only if it is still `sid`, when given)."""
        with self._lock:
            if sid is None or self.session_id == sid:
                self.session_id = 0

    def move(self, x, y, z, duration_ms, **kw) -> Optional[Reply]:
        kw.setdefault("session", self.session_id)
        r = self.link.request(pack_cmd(self.next_seq(), x, y, z, duration_ms, **kw))
        if r is not None and r.verdict == "REJECT_SESSION":
            self.end_session(kw["session"])
        return r

    def reset(self) -> Optional[Reply]:
        sid = self.session_id
        r = self.link.request(pack_ctrl(MSG_RESET, self.next_seq(), session=sid))
        if r is not None:
            if r.verdict == "ACCEPT" and r.session:
                with self._lock:
                    self.session_id = r.session      # we now own the robot
            elif r.verdict == "REJECT_SESSION":
                self.end_session(sid)
        return r

    def status(self) -> Optional[Reply]:
        return self.status_link.request(pack_ctrl(MSG_STATUS, 0))


class PresenceSensor:
    """Simulated person-detection sensor (M7), like a safety laser scanner.

    Reports where a person stands (or that the area is clear) every `period`
    seconds on its own socket with its own sequence numbers. It is not part of
    any planner session. Interlock keeps the last validated report, so a
    sensor that stops talking never makes a person disappear."""

    def __init__(self, host: str, port: int = PORT, period: float = 0.05):
        self.link = Link(host, port, timeout=0.5)
        self.period = period
        self.seq = initial_seq()
        self.zone: Optional[tuple] = None     # (x_min, y_min, x_max, y_max) or None = clear
        self.last_reply: Optional[Reply] = None
        self.sent = 0
        self.acked = 0
        self._lock = threading.Lock()
        self._send_lock = threading.Lock()
        self._run = threading.Event()
        self._thread: Optional[threading.Thread] = None

    def set(self, zone: Optional[tuple]):
        with self._lock:
            self.zone = tuple(float(v) for v in zone) if zone else None

    def report_once(self) -> Optional[Reply]:
        # One report at a time, so sequence numbers reach Interlock in order.
        with self._send_lock:
            with self._lock:
                zone = self.zone
            self.seq += 1
            self.sent += 1
            r = self.link.request(pack_presence(self.seq, zone is not None, zone or (0.0, 0.0, 0.0, 0.0)))
        self.last_reply = r
        if r is not None and r.verdict == "PRESENCE_ACK":
            self.acked += 1
        return r

    def start(self):
        if self._thread and self._thread.is_alive():
            return
        self._run.set()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self):
        self._run.clear()
        if self._thread:
            self._thread.join()

    def running(self) -> bool:
        return bool(self._thread and self._thread.is_alive())

    def _loop(self):
        nxt = time.monotonic()
        while self._run.is_set():
            self.report_once()
            nxt += self.period
            time.sleep(max(0.0, nxt - time.monotonic()))
