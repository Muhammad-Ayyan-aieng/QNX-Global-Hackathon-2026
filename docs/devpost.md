# Devpost submission text

Copy these fields into the Devpost submission form. Keep them in step with the README as the
project changes; every number here is measured (see [testing](testing.md)). The "About the
project" section below is written in Devpost's Markdown + LaTeX format and can be pasted as is.

---

## Project name

Interlock RT

## Tagline (one line)

An independent real-time safety supervisor on QNX 8.0 that lets AI plan robot motion, but never
lets it move the robot unchecked.

## Video

https://youtu.be/z8XdlXNV1Dk (2:51, public from December 10)

## Category

Robotics & Medical

## Built with

`qnx` · `qnx-sdp-8.0` · `c` · `qcc` · `qemu` · `kvm` · `wsl2` · `python` · `ollama` ·
`anthropic-claude` · `html5-canvas` · `server-sent-events`

## Evidence of QNX use (for reviewers)

QNX-specific code: `qnx/src/interlock_controller.c` (timer pulses, `MsgReceive`/`MsgReply`),
`interlock_watchdog.c` (`MsgSendPulse`, liveness by channel), `interlock_validator.c`,
`interlock_gateway.c` (`name_open`, `MsgSend`), `interlock_monitor.c` (resource manager,
`/dev/interlock`), `interlock_telemetry.c`. Build: `qnx/Makefile` (`qcc -Vgcc_ntox86_64`).
Target: QNX SDP 8.0, x86_64, QEMU/KVM. Full setup: `docs/qnx_setup.md`.

**Where the video shows QNX** (2:51; every Studio scene is the live system on the QNX 8.0 target):
0:14 the architecture: six QNX processes, message passing and pulses; 0:31 output from the target,
captured while recording: `uname -a` (QNX 8.0.0), `pidin` with our six processes and their
priorities, `cat /dev/interlock` (our resource manager); 0:44 every move judged on QNX in
microseconds, rejected moves drawn in red; 1:07 a real local AI's unsafe moves rejected (recorded
runs); 1:19 the AI goes silent mid-move: watchdog stop; 1:38 a second program refused, the
validator killed (`slay`), every command fails closed; 1:51 a person walks in: the QNX controller
brakes on its own; 2:08 a CPU hog at QNX priority 45 with the 1 ms control-loop histogram from
`interlock_ctl`; 2:27 measured results.

**New project:** created from scratch during the submission period (first commit 21 November 2026);
nothing existed before. The milestone reports in `docs/milestones/` record what was built and when.

**Codelab (Best Codelab / Tutorial field):** https://github.com/Muhammad-Ayyan-aieng/QNX-Global-Hackathon-2026/tree/main/codelab

**Build and run:** QNX SDP 8.0 · target x86_64 QEMU image made with `mkqnximage` · toolchain `qcc`
(`gcc_ntox86_64`, GCC 12.2.0) · steps in the README, section "Build and run". License: MIT.

---

## About the project

## Inspiration

AI is starting to drive real machines: robot arms, mobile robots, lab automation. Language-model planners are impressive, but they make mistakes no deterministic controller would: a move that is far too fast, a straight-line path that cuts through the spot where a person is standing, a command that arrives late, or the AI process simply hanging mid-move.

The usual answer is "make the AI better". We wanted the opposite: **assume the AI will be wrong sometimes, and make that harmless.** Industrial machines already have *interlocks*, independent mechanisms that block unsafe motion no matter what the main controller wants. Interlock RT applies that idea to AI-generated commands, on an operating system built for exactly this kind of guarantee: QNX.

> **Let AI think. Let Interlock verify.**

## What it does

The AI planner only *proposes* moves (a target point and a duration). Interlock RT, running on QNX 8.0, *decides*:

- **Every proposal is checked on QNX in about 1 µs**: workspace limits, the *whole path* against an operator keep-out zone, and speed and acceleration. Interlock never trusts motion values from the AI; it derives them from the distance $d$ between the robot's real position and the target, and the requested duration $T$, assuming a smooth accelerate–decelerate profile:

$$v_{\text{peak}} = \frac{2d}{T}, \qquad a_{\text{peak}} = \frac{4d}{T^2}$$

- **Corrupted, replayed and late messages are rejected** (CRC, sequence numbers, and a lateness check that needs no clock synchronisation).
- **The robot is safe by default.** It moves only while a QNX watchdog keeps sending an *enable* signal. If the AI goes silent, or a safety process crashes, the signal stops and the robot brakes along its already-approved path. From speed $v$ at the maximum deceleration $a$ it stops after

$$t_{\text{stop}} = \frac{v}{a}, \qquad d_{\text{stop}} = \frac{v^2}{2a}$$

  Measured on QNX: from $0.398\ \text{m/s}$ the robot stopped in $398.6\ \text{ms}$ over $0.0792\ \text{m}$, matching the formula.
- **People are protected while the robot moves.** A person sensor (simulated, modelled on a safety laser scanner) reports where a person stands. In the spirit of ISO/TS 15066 speed and separation monitoring, the robot must stay further than its stopping distance from them:

$$S(v) = v\,T_r + \frac{v^2}{2a} + C$$

  The validator refuses any move whose path would pass closer than $S$ at the move's own peak speed. The QNX controller re-checks the remaining path **every millisecond** and brakes on its own when a person steps in.
- **Interlock Studio** shows it live in the browser, drawing the robot **only from QNX telemetry**. A move the AI proposed but Interlock rejected appears as a red line the robot never follows.

## How we built it

Interlock RT is **six small QNX 8.0 processes**, each in its own protected address space, connected only by QNX **native message passing and pulses**:

| Process | Priority | Job |
|---|---|---|
| watchdog | 60 | Every 10 ms: is the AI's heartbeat fresh, and is the validator alive? Then send *enable* |
| controller | 50 | Owns the robot state; 1 kHz motion loop driven by a timer pulse; brakes if *enable* stops |
| validator | 40 | Applies every safety rule; never touches the network |
| gateway | 30 | UDP in, `MsgSend` to the validator; *fails closed* if it is unreachable |
| telemetry | 20 | Streams the real robot state to the host at 50 Hz (read-only) |
| monitor | 10 | A **resource manager**: `cat /dev/interlock` shows live status on the target |

Every process is a single `MsgReceive()` loop: no threads, no locks, no shared memory. When a process dies, the kernel destroys its channel, so the next pulse to it fails. That *is* the liveness check.

We built everything with `qcc` from QNX SDP 8.0 and ran it on QNX 8.0 in **QEMU with KVM**, inside WSL2 on an ordinary Windows laptop, with no target hardware. The host side is Python: planners (scripted, adversarial, and real LLM planners, a **local model via Ollama** and optionally Claude, which are deliberately *not* told the limits), a mission runner, and Studio. All of it is treated as untrusted.

**Results on QNX:** 13/13 rule scenarios, 23/23 fail-safe checks and 18/18 person-safety checks. With a **live local AI** (`qwen2.5:3b` on the laptop's CPU) planning the pick → inspect → pack task, the model made mistakes nobody scripted. Once it invented a "packing" spot **inside the operator zone**, and in another run it asked for move durations of **11.5 days**. Interlock rejected every one, and **in every telemetry frame (up to 9,714 per run) the robot stayed on an approved path**: never in the operator zone, never outside the workspace.

**Stress tests on QNX:** 20 random AI dropouts mid-move were each detected at $201$–$210\ \text{ms}$ (timeout $200\ \text{ms}$), and braking started $\le 0.1\ \text{ms}$ later. 10 kills of the safety-checking process led to braking within $19\ \text{ms}$. Of **3,000 fuzzed messages, 0 unsafe ones were accepted**, and **100/100 random safe moves** went through. With a CPU hog at every priority level, the $1\ \text{ms}$ control loop kept its timing under any load below it, which is exactly what QNX's priority scheduling promises.

**A person steps in front of a full-speed move (20 trials):** the QNX controller started braking $0.2$–$1.1\ \text{ms}$ after the sensor report, with no planner or host involved, and the robot stopped $0.18\ \text{m}$ from the person. In all 500 telemetry frames it kept the required $0.10\ \text{m}$ clearance. A slow move past a standing person was accepted and ran to the end: no false stops.

## Challenges we ran into

- **The clocks didn't agree, and not just by an offset.** Our first stale-message check assumed the host and QNX clocks tick at the same rate. Testing proved otherwise: QNX in QEMU, nested inside WSL2, ran **7–9 % apart** from the host, so after about a second every message looked late and the robot braked for no reason. We measured the drift and redesigned the check: Interlock fits a least-squares line (offset + drift rate) through the last 2 s of on-time messages and measures each new message against it:

$$\text{excess}_i = \big(s_i - \hat{s}(t_i)\big) - \min_j\big(s_j - \hat{s}(t_j)\big), \qquad s_i = t^{\text{local}}_i - t^{\text{sent}}_i$$

  On-time messages now show under 1 ms of lateness, while a message 300 ms late is still rejected.
- **Getting QNX 8.0 running with no hardware**: WSL2, QEMU bridge networking, SSH-key system images and a flaky local DNS. We documented every step as a reproducible guide.
- **Bugs in our own host code** (a stale-telemetry race, sequence numbers restarting per session, an encoder that crashed on an AI-proposed value too large for the wire format). Each time, Interlock behaved correctly: it rejected the replayed sequence and kept the robot on approved paths. That was the best possible confirmation of the design.
- **A starved virtual machine.** When another job used all 14 CPU threads, the QNX VM's 1 ms control loop stretched to seconds. Interlock's dead-man design stopped the robot every time the *enable* signal was late, and it never left an approved path. Failing safe is the right answer when timing can't be guaranteed.

## What we learned

- QNX message passing makes a safety architecture *simple*. Synchronous `MsgSend`/`MsgReceive`/`MsgReply`, pulses and timer pulses replace threads, locks and polling, and **priority inheritance** means a server works at its client's priority, which we could see directly in `pidin`.
- **"Fail safe" has to be the default, not a message.** An explicit "stop" command can be lost along with whatever failed; a missing *enable* signal cannot.
- **Report timing honestly.** Our worst 1 ms control-loop period inside nested virtualization was 5.67 ms. That describes the test environment, not QNX, and we say so rather than overclaim.

## What's next

Cryptographically authenticated planner and sensor messages (today's session IDs and sequence numbers stop accidental cross-talk and replays, not a determined attacker), a real safety laser scanner with the person's own approach speed added to the separation distance, joint-level arm kinematics, a stronger AI planner, and running on a Raspberry Pi 5 for real-hardware timing.

*Interlock RT is a prototype, not a certified safety system.*
