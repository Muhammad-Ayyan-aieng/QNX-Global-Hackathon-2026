# Interlock RT documentation

Interlock RT is an independent real-time safety supervisor for AI-driven robots, built on
QNX 8.0. An AI planner *proposes* a movement. Interlock RT, running on QNX, *decides*
whether that movement is allowed to reach the robot.

This folder documents the whole project: what we built in each milestone, how we built it,
which technologies we used, and why we chose them.

## Start here

| If you want to… | Read |
|---|---|
| Understand the project in 5 minutes | [Project overview](../README.md) |
| See the plan and the status of every milestone | [Milestones](milestones/README.md) |
| Understand how the parts fit together | [Architecture](architecture.md) |
| Know which tools and libraries we use, and why | [Technology stack](tech-stack.md) |
| Understand a specific design choice | [Design decisions](decisions.md) |
| Reproduce our QNX 8.0 setup step by step | [QNX setup guide](qnx_setup.md) |

## Reference

| Document | Contents |
|---|---|
| [Protocol](protocol.md) | Byte-level wire format between the host and QNX |
| [Safety rules](safety_rules.md) | Every rule, its order, its maths and its verdict |
| [Testing](testing.md) | How we test, on the host and on QNX, and the results |
| [Video script](video_script.md) | Shot list, narration and checklist for the demo video |
| [Codelab](../codelab/README.md) | Bonus-prize tutorial: QNX 8.0 on Windows, from zero to message passing, timer pulses and a resource manager |
| [Illustrated guide (PDF)](Interlock_RT_Guide.pdf) | How it works, every screen and button with screenshots, in one document (snapshot of November 24: milestones 0–5; see [M7](milestones/M7-person-safety.md) for person safety) |

## Milestones

| # | Milestone | Status |
|---|---|---|
| M0 | [Environment and toolchain](milestones/M0-environment.md) | ✅ Done (Nov 21) |
| M1 | [Safety core on QNX 8.0](milestones/M1-safety-core.md) | ✅ Done (Nov 21) |
| M2 | [Fail-safe runtime](milestones/M2-fail-safe-runtime.md) | ✅ Done (Nov 21) |
| M3 | [Robot simulator and AI planner](milestones/M3-simulator-and-planner.md) | ✅ Done (Nov 23) |
| M4 | [Fault injection and real-time evidence](milestones/M4-fault-injection-and-evidence.md) | ✅ Done (Nov 23) |
| M5 | [Dashboard and product polish](milestones/M5-dashboard.md) | ✅ Done (Nov 23) |
| M7 | [Person safety (speed and separation)](milestones/M7-person-safety.md) | ✅ Done (Nov 29) |
| M6 | [Submission](milestones/M6-submission.md) | Planned (Dec 10–15) |

## Conventions used in these docs

* **Done** sections describe what exists in the repository and was verified. Numbers are
  measured, not estimated, and say where they were measured.
* **Planned** sections describe intent. They can change, and they are marked as plans.
* Timing measured in QEMU is reported as *observed* behaviour. We do not claim hard
  real-time guarantees that would need real hardware and formal analysis.
* Interlock RT is a prototype. It is not a certified safety system.
