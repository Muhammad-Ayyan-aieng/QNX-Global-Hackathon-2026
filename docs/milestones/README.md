# Milestones

The project is split into eight milestones (M7 was added after M5). Each one ends in something that runs and can be
demonstrated, so if time runs out, the latest finished milestone is still a working product.

We build the hardest and most important piece first, the safety supervisor on QNX, and
leave the visual parts (simulator and dashboard) for later.

| # | Milestone | Goal in one line | Status | Dates |
|---|---|---|---|---|
| M0 | [Environment and toolchain](M0-environment.md) | QNX 8.0 builds and boots on our Windows laptop | ✅ Done | Nov 21 |
| M1 | [Safety core on QNX 8.0](M1-safety-core.md) | QNX accepts or rejects proposed moves, end to end | ✅ Done | Nov 21 |
| M2 | [Fail-safe runtime](M2-fail-safe-runtime.md) | Robot stops safely when the AI or Interlock fails | ✅ Done | Nov 21 (planned Nov 24–30) |
| M3 | [Robot simulator and AI planner](M3-simulator-and-planner.md) | A real AI drives a simulated arm through Interlock | ✅ Done | Nov 23 (planned Nov 22–27) |
| M4 | [Fault injection and real-time evidence](M4-fault-injection-and-evidence.md) | Repeatable fault tests and timing proof under load | ✅ Done | Nov 23 (planned Nov 28 – Dec 3) |
| M5 | [Dashboard and product polish](M5-dashboard.md) | Live view of decisions, health and timing (built around M4) | ✅ Done | Nov 23 (planned Dec 4–9) |
| M7 | [Person safety](M7-person-safety.md) | The robot keeps its distance from a person and stops on its own when one steps in | ✅ Done | Nov 29 (first run Nov 26) |
| M6 | [Submission](M6-submission.md) | Public repo, video, Devpost entry, codelab | Planned | Dec 10–15 |

Hackathon deadline: **December 15, 2026, 7:00 pm GMT.**

## How the milestones build on each other

```
M0 environment ──► M1 safety core ──► M2 fail-safe runtime ──► M3 simulator + AI
                     (QNX decides)      (QNX enforces)            (AI proposes)
                                                                     │
                     M6 submission ◄── M5 dashboard ◄── M4 fault injection + evidence
```

* **M1** answers "can QNX decide correctly and quickly?"
* **M2** answers "does the robot stay safe when something breaks?"
* **M3** answers "does it work with a real AI, not just scripted commands?"
* **M4** answers "can we prove it, with numbers, under stress?"
* **M7** answers "does it protect a person who walks into the cell?"
* **M5 and M6** make it understandable to judges and users.

## Minimum viable product

If time becomes short, the submission must at least have the items below. These come from
the original project plan.

| MVP item | Covered by | Status |
|---|---|---|
| QNX 8.0 runs in QEMU | M0 | ✅ |
| The safety supervisor runs on QNX | M1 | ✅ |
| The host can send movement commands to the supervisor | M1 | ✅ |
| Interlock validates movement limits | M1 | ✅ |
| Interlock rejects dangerous commands | M1 | ✅ |
| The simulator executes only approved commands | M3 | ✅ (1,222 telemetry frames checked) |
| A missing AI heartbeat triggers the safe state | M2 | ✅ |
| At least three fault scenarios are demonstrated | M1 (13 scripted), M4 (live) | ✅ scripted |
| Command-validation timing is measured and shown | M1 (measured), M5 (shown) | ✅ measured |

## Template used for every milestone document

Every milestone document follows the same structure, so they are easy to compare:

1. **Summary**: one paragraph
2. **Goals and acceptance criteria**: how we know it is done
3. **What we built**: the parts
4. **How we built it**: steps and key code
5. **Technology used and why**
6. **Problems we hit and how we solved them**
7. **Results**: measured, with where they were measured
8. **Limitations and open items**: honest list
9. **Next**: what the following milestone picks up
