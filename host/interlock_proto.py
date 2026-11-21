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
VERSION = 2
PORT = 5555

MSG_COMMAND, MSG_HEARTBEAT, MSG_RESET, MSG_STATUS = 1, 2, 3, 4

CMD_FMT = "<IHHIQ3fII"      # 40 bytes
CTRL_FMT = "<IHHIQI"        # 24 bytes
REPLY_FMT = "<IHHIffIHHI"   # 32 bytes

VERDICTS = [
    "ACCEPT", "REJECT_MALFORMED", "REJECT_CRC", "REJECT_SEQUENCE",
    "REJECT_DURATION", "REJECT_WORKSPACE", "REJECT_KEEPOUT",
    "REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_UNAVAILABLE",
    "REJECT_STALE", "REJECT_BUSY", "REJECT_SAFE_STATE",
    "HEARTBEAT_ACK", "STATUS_ACK",
]
MODES = {0: "NORMAL", 1: "BRAKING", 2: "SAFE_STOP", 0xFFFF: "UNKNOWN"}
FAULTS = {0: "NONE", 1: "STARTUP", 2: "ENABLE_TIMEOUT", 3: "HEARTBEAT_LOST",
          4: "VALIDATOR_DOWN", 0xFFFF: "UNKNOWN"}


def now_us() -> int:
    return time.monotonic_ns() // 1000


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def pack_cmd(seq, x, y, z, duration_ms, sent_us=None, corrupt_crc=False, truncate=0) -> bytes:
    sent = now_us() if sent_us is None else sent_us
    body = struct.pack(CMD_FMT[:-1], MAGIC, VERSION, MSG_COMMAND, seq, sent, x, y, z, duration_ms)
    pkt = body + struct.pack("<I", crc32(body) ^ (1 if corrupt_crc else 0))
    return pkt[:-truncate] if truncate else pkt


def pack_ctrl(msg_type, seq, sent_us=None) -> bytes:
    sent = now_us() if sent_us is None else sent_us
    body = struct.pack(CTRL_FMT[:-1], MAGIC, VERSION, msg_type, seq, sent)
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

    @staticmethod
    def parse(data: bytes) -> "Reply":
        if len(data) != struct.calcsize(REPLY_FMT):
            raise ValueError(f"bad reply length {len(data)}")
        magic, ver, verdict, seq, measured, limit, ns, mode, fault, crc = struct.unpack(REPLY_FMT, data)
        if magic != MAGIC or ver != VERSION or crc != crc32(data[:-4]):
            raise ValueError("reply failed integrity check")
        name = VERDICTS[verdict] if verdict < len(VERDICTS) else f"UNKNOWN({verdict})"
        return Reply(name, seq, measured, limit, ns, MODES.get(mode, str(mode)), FAULTS.get(fault, str(fault)))


class Link:
    """One UDP socket = one request/reply at a time."""

    def __init__(self, host: str, port: int = PORT, timeout: float = 1.0):
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(timeout)
        self.lock = threading.Lock()

    def request(self, pkt: bytes) -> Optional[Reply]:
        with self.lock:
            self.sock.sendto(pkt, self.addr)
            try:
                data, _ = self.sock.recvfrom(64)
            except socket.timeout:
                return None
        return Reply.parse(data)


class Heartbeat:
    """Sends planner heartbeats on its own socket every `period` seconds."""

    def __init__(self, host: str, port: int = PORT, period: float = 0.05):
        self.link = Link(host, port, timeout=0.5)
        self.period = period
        self.seq = 0
        self.last_sent = 0.0
        self.last_reply: Optional[Reply] = None
        self._run = threading.Event()
        self._thread: Optional[threading.Thread] = None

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
            self.last_reply = self.link.request(pack_ctrl(MSG_HEARTBEAT, self.seq))
            nxt += self.period
            time.sleep(max(0.0, nxt - time.monotonic()))


class Session:
    """A planner session: commands, reset and status over one link."""

    def __init__(self, host: str, port: int = PORT):
        self.link = Link(host, port)
        self.status_link = Link(host, port, timeout=0.5)
        self.seq = 0

    def next_seq(self) -> int:
        self.seq += 1
        return self.seq

    def move(self, x, y, z, duration_ms, **kw) -> Optional[Reply]:
        return self.link.request(pack_cmd(self.next_seq(), x, y, z, duration_ms, **kw))

    def reset(self) -> Optional[Reply]:
        return self.link.request(pack_ctrl(MSG_RESET, self.next_seq()))

    def status(self) -> Optional[Reply]:
        return self.status_link.request(pack_ctrl(MSG_STATUS, 0))
