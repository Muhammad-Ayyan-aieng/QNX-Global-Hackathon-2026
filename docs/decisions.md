# Design decisions

A short record of the important choices: what we decided, what else we considered, and why.
Each entry says which milestone made the decision.

## Architecture

### D1. The AI proposes, Interlock decides (M1)
**Decision:** the AI never talks to the robot. Every move passes through Interlock on QNX.
**Alternatives:** safety checks inside the AI application; trusting the model's own guardrails.
**Why:** AI output is not predictable, and checks that live inside the same program can be
bypassed by the same bug. An independent supervisor is the established pattern in machine
safety (interlocks, safety controllers). We apply it to AI-generated commands.

### D2. Separate processes for gateway and validator (M1)
**Decision:** the network code and the safety logic run in different QNX processes.
**Alternatives:** one process with two threads.
**Why:** in QNX, each process has its own protected memory. A crash or memory bug in the
network-facing gateway cannot corrupt the validator. This is the main benefit of a microkernel
OS, and it costs almost nothing in performance (about 1 µs per decision measured end to end
inside the validator).

### D3. The gateway does not parse (M1)
**Decision:** the gateway forwards raw bytes; the validator does all checking.
**Alternatives:** check size and CRC in the gateway.
**Why:** if the gateway checked anything, the safety decision would be split across two
places. Keeping the edge "dumb" means all safety logic is in one small, tested place.

### D4. Fail closed (M1)
**Decision:** if the validator cannot be reached, the gateway rejects every command with
`REJECT_UNAVAILABLE`.
**Alternatives:** queue commands until the validator returns; let them through.
**Why:** a missing safety check must never mean "allowed". Queued commands would be stale by
the time they ran.

### D5. Safe by default with enable signals (M2)
**Decision:** the controller moves only while it receives ENABLE pulses (every 10 ms). Silence
for 30 ms means brake. It also starts in SAFE_STOP after power-up.
**Alternatives:** send an explicit "stop" message on faults.
**Why:** an explicit stop can be lost, along with whatever failed. A dead-man design covers
faults we did not foresee. We still send a FAULT pulse as a fast path (braking starts in the
same millisecond), but safety never depends on it arriving.

## Safety logic

### D6. Derive velocity and acceleration; never trust reported values (M1)
**Decision:** commands contain only a target and a duration. Interlock computes peak velocity
(2d/T) and acceleration (4d/T²) from its own record of the robot's position.
**Alternatives:** the planner sends velocity and acceleration, and Interlock checks them.
**Why:** a planner could report "slow" and ask for something fast. An independent supervisor
must compute the demands itself.

### D7. Check the whole path, not only the target (M1)
**Decision:** the straight-line path from the current position to the target must not touch
the keep-out zone.
**Why:** a move can start and end in safe places and still pass through the operator's area
(scenario 7).

### D8. Sequence numbers advance for every authentic command, even rejected ones (M1)
**Decision:** once a command passes the CRC and value checks, its sequence number becomes the
new minimum, whether it is accepted or not.
**Why:** an old packet replayed later must never be executed, even if it was valid when first
sent.

### D9. Fixed rule order, first violation wins (M1)
**Decision:** structure → integrity → values → sequence → duration → workspace → keep-out →
velocity → acceleration.
**Why:** never interpret data before it is proven well-formed and authentic. A single clear
reason per rejection makes behaviour easy to explain and test.

### D10. CRC-32 for integrity, not security (M1)
**Decision:** CRC-32 detects corruption. Authentication is out of scope for the prototype.
**Why:** CRC is cheap and matches Python's `zlib.crc32`. We state plainly that CRC does not
stop a deliberate attacker; signed messages are future work.

## Protocol and code

### D11. Fixed-size binary records over UDP (M1)
**Alternatives:** JSON over TCP; protobuf.
**Why:** fixed 32-byte commands are easy to validate completely: one size check, then every
field has exactly one meaning. UDP avoids retransmission, so we drop a late command instead of
delivering it late.

### D12. Rules in plain C with no OS calls (M1)
**Why:** the same `interlock_rules.c` compiles with gcc for fast host unit tests and with qcc
for QNX. What we test is exactly what runs.

### D13. C, not C++ or Rust, on the target (M1)
**Why:** QNX's APIs are C. The trusted code stays small and easy to review, and `qcc` builds it
with no extra toolchain setup. Rust on QNX 8.0 is possible but would cost setup time we need
for features.

## Environment

### D14. WSL2 Ubuntu as the build host instead of native Windows (M0)
**Why:** QNX's `mkqnximage` lists QEMU only for Linux hosts; on Windows it supports VMware and
VirtualBox. QNX's own blog documents WSL2 with QEMU. Putting the SDP, QEMU and the scripts in
one Linux environment avoids juggling two hosts.

### D15. QEMU with KVM instead of VirtualBox or VMware (M0)
**Why:** QEMU is mkqnximage's default target, it is free, it runs headless, and with KVM it
runs at near-native speed. That matters for meaningful timing numbers.

### D16. libvirt bridge networking (M0)
**Why:** mkqnximage's QEMU script uses `-netdev bridge` and prefers libvirt's `virbr0`. This
gives the VM a real IP that the host can send UDP to.

### D17. SSH key in the image (M0)
**Why:** the QNX image's sshd has `PasswordAuthentication no`. `--ssh-ident` is QNX's
documented way to authorize a key, and it makes deploys fully scriptable.

### D18. Deploy to `/data/interlock` and delete before copying (M1)
**Why:** QNX's sftp-server will not overwrite an existing executable in place. A dedicated
folder on the persistent data partition keeps binaries and logs together.

### D19. Build from the terminal rather than an IDE plugin (M0)
**Why:** the QNX Toolkit extension installs from Microsoft's VS Code marketplace, which Cursor
does not use. Make and scripts also work the same for judges.

### D20. MIT license (M0)
**Why:** short, permissive and detected by GitHub, as the hackathon requires.

## Fail-safe runtime (M2)

### D21. The controller owns the robot state (M2)
**Decision:** position and speed live in `interlock_controller`. The validator reads them through
STATUS before every check and never changes them.
**Alternatives:** keep tracking the position in the validator (as in M1).
**Why:** one owner, no copies to drift apart. The rules always check against where the robot
really is, including after braking.

### D22. Braking stays on the approved segment (M2)
**Decision:** brake at the maximum deceleration along the segment being executed, clamped to its
end.
**Alternatives:** stop "in place" instantly; brake along any direction.
**Why:** an instant stop is physically impossible. Braking along the validated path is the only
motion guaranteed to stay inside checked space, including the keep-out check.

### D23. Heartbeats pass through the validator (M2)
**Decision:** the gateway forwards heartbeats like any other message; the validator checks them
and pulses the watchdog.
**Alternatives:** the gateway pulses the watchdog directly.
**Why:** keeps the gateway "dumb" (D3). A forged, replayed or stale heartbeat can never keep a dead
planner alive.

### D24. Validator liveness by pulse, not by process list (M2)
**Decision:** the watchdog sends a PING pulse every 10 ms; failure means the validator is gone.
**Why:** QNX destroys a dead process's channel, so this is immediate and needs no polling of
`/proc`.

### D25. Drift-tolerant freshness (M2)
**Decision:** lateness is measured against a least-squares line (offset + drift rate) through
the last 2 s of on-time messages; only on-time messages are recorded.
**Alternatives:** synchronise clocks (NTP or PTP); assume a constant offset (our first version).
**Why:** clock synchronisation adds a dependency and would itself need protecting. The constant
offset version **failed in testing**: QNX in QEMU-in-WSL2 and the host ran 7–9 % apart, so after
about 1 s everything looked stale. The line fit handles that and keeps rejecting 300 ms late
messages.

### D26. Status as a read-only resource manager (M2)
**Decision:** `/dev/interlock`, mode 0444, served by a priority-10 process.
**Alternatives:** a custom status tool; a writable control file.
**Why:** `cat` works on any QNX target with nothing to install. Read-only means limits cannot be
changed at runtime from outside, and low priority means diagnostics never compete with safety.

## Simulator and AI planner (M3)

### D27. Telemetry is a separate, read-only QNX process (M3)
**Decision:** `interlock_telemetry` (priority 20) polls the controller's STATUS and streams it over UDP.
**Alternatives:** the controller sends telemetry itself; the gateway streams it.
**Why:** the controller is the trusted core and stays off the network (D2). The gateway stays
"dumb" (D3). A separate, low-priority, read-only process cannot affect motion.

### D28. The simulator draws only telemetry (M3)
**Decision:** the browser shows the robot exactly where QNX says it is, never where a planner asked
it to go. Proposals are drawn separately as accepted (green) or rejected (red) lines.
**Why:** this makes the architecture visible. A rejected move is a line the robot never follows,
and the M3 invariant check (1,222 frames) proves it numerically.

### D29. The AI is not told the limits (M3)
**Decision:** the Claude planner knows the cell, the operator zone and the locations, is told to
work quickly, and is **not** told the speed or acceleration limits.
**Alternatives:** give the model every limit so it never errs.
**Why:** a deployed AI planner will not perfectly know or respect every constraint, especially
under time pressure. Not telling it makes the demo honest: real mistakes, real rejections, and
re-planning from Interlock's reasons. A stronger planner does not make Interlock unnecessary.

### D30. Structured output, but no host-side validation of values (M3)
**Decision:** a JSON schema guarantees the model's reply parses into moves. The host does **not**
check coordinates or durations before sending them.
**Why:** parse failures are a host problem, so we prevent them. Checking safety is Interlock's job
alone. A host-side "pre-filter" would hide exactly the mistakes Interlock exists to catch.

### D31. Sequence numbers start from wall-clock milliseconds (M3)
**Decision:** every new session and heartbeat stream starts its sequence at the current time in ms.
**Why:** found in testing: a second session starting at 1 was **correctly** rejected as a replay.
Clock-based starts continue above any earlier session without shared state.

### D32. Standard-library web server with Server-Sent Events (M3)
**Decision:** `http.server` + SSE + one self-contained HTML/canvas page.
**Alternatives:** a web framework with WebSockets; a desktop GUI.
**Why:** nothing to install, one-way streaming is all a viewer needs, works in any browser on Windows
through WSL2's localhost forwarding, and the files are easy for judges to read.

### D33. A local model through a minimal Windows relay (M3)
**Decision:** use the Ollama install and models already on Windows, reached from WSL through
`ollama_bridge.py`, which listens only on the WSL virtual adapter and accepts only that subnet.
**Alternatives:** reinstall Ollama in WSL (about 3.5 GB over a mobile hotspot); set
`OLLAMA_HOST=0.0.0.0` (exposes the models to every network); WSL mirrored networking (risks the
QEMU bridge).
**Why:** no download, no system setting changes, and the smallest possible exposure.

### D34. Encode impossible AI output instead of rejecting it on the host (M3)
**Decision:** values the wire format cannot carry are mapped to the nearest still-invalid value
(duration 0 / `UINT32_MAX`, coordinate ±∞) and sent, so QNX rejects them.
**Why:** found when the local model's duration crashed the encoder. Rejecting on the host would move
safety judgement off QNX (against D30); silently clamping into a valid range could turn an invalid
proposal into an accepted one. This way the AI's mistake still reaches Interlock, and the log
records the original value.

### D35. Planner sessions, opened by RESET and ended by a safe stop (M4)
**Decision:** protocol v3 adds a session ID. An accepted RESET while the robot is stopped opens a
session; its random ID (from `/dev/urandom`) is returned once, in that reply, and must be carried by
every later command, heartbeat and RESET. A safe stop ends it. Without a session only session-0
heartbeats and an opening RESET pass.
**Alternatives:** trust the source IP/port (spoofable, and NAT/WSL hides it); full cryptographic
authentication now (needs key distribution; more than a prototype can justify).
**Why:** found in M3 testing, where a forgotten Studio window kept the robot enabled after the real
planner stopped. Sessions close that class of accident at almost no cost, and tying the session to
the safe-stop cycle means ownership can only change while the robot is stopped. The check runs
before the sequence check, so strangers cannot disturb the owner's numbering. It is not
authentication, and we say so.
