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

### D5. Safe by default with enable signals (planned, M2)
**Decision:** the controller moves only while it receives regular enable pulses. Silence
means brake.
**Alternatives:** send an explicit "stop" message on faults.
**Why:** an explicit stop can be lost, along with whatever failed. A dead-man design covers
faults we did not foresee.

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
