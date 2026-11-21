# M5: Dashboard and product polish

**Status:** Planned, December 10–12, 2026
*This is a plan. Sections 6–8 will be filled in when the milestone is done.*

## 1. Summary

A live web dashboard that makes Interlock's decisions visible and understandable: where the
arm is, what the AI asked for, what Interlock decided and why, how healthy the system is, and
how fast the decisions are. It also gets a polished one-command start so a new user can run
the whole demo.

## 2. Goals and acceptance criteria

| Criterion | How we will show it |
|---|---|
| Shows robot position, speed and mode live | Updates at least 10 times per second |
| Shows every proposed command and its verdict, with the reason in plain words | For example: "Rejected: path crosses operator zone" |
| Shows AI heartbeat and sensor freshness | Green, amber or red indicators with the age in ms |
| Shows timing statistics | Average, p99 and max validation time; loop jitter histogram |
| Lets the user trigger faults | Buttons that run M4 scenarios during the demo |
| One-command start | `scripts/demo.sh` boots or uses the VM, deploys, starts everything and opens the dashboard |

## 3. What we plan to build

* **Backend:** a small Python web server that collects telemetry and verdicts and reads
  `/dev/interlock/stats` over SSH, then pushes updates to the browser.
* **Frontend:** a single page with the arm view, a decision log, health tiles and timing
  charts.
* **Read-only by design:** the dashboard can trigger *test* faults but cannot change safety
  limits.

## 4. How we plan to build it

1. Reuse the M3 telemetry stream; add a verdict stream from the gateway.
2. Use WebSockets to push to the browser.
3. Keep the dashboard thin, with no safety logic, so a dashboard bug cannot affect safety.

## 5. Technology and why

| Technology | Why |
|---|---|
| **Python web backend** | Same language as the host tools; simple to run in WSL; reachable from the Windows browser through `localhost` |
| **WebSockets** | Push updates instantly without polling |
| **Plain HTML/JS page** | No build step; easy for judges to run |

## 6–8. Problems, results, limitations

*To be filled in during the milestone.*

## 9. Next

[M6](M6-submission.md) packages everything for the judges.
