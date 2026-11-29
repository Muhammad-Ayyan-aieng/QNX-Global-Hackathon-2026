# Demo video script (target 2:50, hard limit 3:00)

The rules: under 3 minutes, public on YouTube, shows the project **running on the device it was
built for** (QNX 8.0 in QEMU), and **no copyrighted music or third-party trademarks** without
permission. Judges may score on the video alone, so every shot must prove something.

## Final cut (November 29): 2:51

Produced from the live system: a script drove Interlock Studio in a browser against the QNX 8.0
target (Edge DevTools screencast) and recorded what happened. The narration was placed against
real events (a rejection, the brake, the safe stop), not fixed times. Cards (title, architecture,
local-AI results, evidence, close) are animated HTML; the terminal scene replays output captured
from the target at recording time. Synthesized narration (offline Windows voice), burned-in
captions, no music.

| Time | Scene |
|---|---|
| 0:00 | Title: the problem |
| 0:14 | Architecture: the AI proposes, six QNX processes decide |
| 0:31 | QNX 8.0 target: `uname -a`, `pidin`, `cat /dev/interlock` |
| 0:44 | Live mission: too fast and through the operator zone, both rejected; the planner re-plans |
| 1:07 | Recorded local-AI mistakes: `REJECT_KEEPOUT`, `REJECT_DURATION` |
| 1:19 | The AI goes silent mid-move: watchdog stop, heartbeat restored, Reset |
| 1:38 | Second program refused; validator killed, fail closed; Reset restarts it |
| 1:51 | A person walks in: the controller brakes on its own |
| 2:08 | CPU hog at priority 45: control-loop histogram |
| 2:27 | Measured evidence |
| 2:44 | Close: repository link |

The shot list below is the plan the final cut was built from.

## Before recording (10 minutes)

1. **Free the CPU.** Close heavy jobs (optimizers, games, extra browser tabs). Check in Ubuntu:
   `uptime` → load average below 2.
2. **Local AI (optional shot):** in a Windows terminal: `python host\ollama_bridge.py` (leave open).
3. **Everything else, one command** (Ubuntu, repo root): `bash scripts/demo_prep.sh`
4. Open **http://localhost:8090** in the browser, **full screen** (F11), zoom 110–125 % for legibility.
5. Open one Ubuntu terminal with a large font (e.g. 18 pt), dark background.
6. **Privacy:** close email, chat and anything showing your name, email address or phone; hide the
   Windows taskbar if it shows notifications. Don't show product logos you don't need.
7. **Recorder:** Windows Game Bar (`Win + Alt + R`) or OBS, 1920×1080, 30 fps. Record narration
   separately if your room is noisy, and use **no music** (or a royalty-free track you have rights to).
8. Do a full dry run once. The local model is unpredictable; record its shot twice and keep the
   better take.

## Shot list

| Time | Screen | Narration (read slowly) | What it proves |
|---|---|---|---|
| **0:00–0:15** | Title card: *"Interlock RT — Let AI think. Let Interlock verify."* (plain text on dark background) | "AI is starting to drive robots. But AI planners make mistakes: too fast, through the place where a person stands, or they simply crash mid-move. Interlock RT makes those mistakes harmless." | The problem |
| **0:15–0:35** | The architecture diagram from the README (zoomed) | "The AI only *proposes* moves. Six small QNX 8.0 processes decide: a watchdog, a 1-kilohertz controller, a validator, a network gateway, telemetry, and a resource manager. They talk only through QNX message passing." | Design, QNX-native |
| **0:35–0:55** | Terminal: `ssh root@<ip> 'uname -a; pidin \| grep interlock; cat /dev/interlock'` | "This is real QNX 8.0. Here are our six processes with their real-time priorities, and `/dev/interlock`, a QNX resource manager showing live status. The robot starts in safe stop: it won't move until a planner proves it's alive." | Runs on QNX 8.0 |
| **0:55–1:25** | Studio, **Mission** tab, planner **Scripted**, press **Run task** | "A planner rushes a pick-inspect-pack task. Too fast to the bin: rejected, with the measured speed. Straight through the operator zone: rejected. The planner re-plans: slower, then around the zone. The arm is drawn only from QNX telemetry, so it never follows a red line." | Rules + re-planning, live |
| *(optional, 1:15–1:25)* | Studio, planner **Local AI (Ollama)** | "With a real local AI model, the same thing: it proposes moves twice the speed limit. Interlock rejects every one." | Real AI mistakes |
| **1:25–1:45** | **Faults** tab → **AI goes silent** | "Now the AI crashes. Two hundred milliseconds without a heartbeat, and the watchdog withdraws the enable signal. The controller brakes in the same millisecond and stops. Safe by default." Then **Reset** (heartbeat on). | Fail-safe |
| **1:45–2:00** | **Second program**, then **Kill validator** | "A second program tries to command, reset, or keep the robot alive: refused, it's not the planner's session. And if we kill the validator itself, QNX notices the dead process, the robot stops, and every command fails closed." Then **Reset** (Studio starts the validator again on QNX and resumes). | Sessions, fail closed |
| **2:00–2:15** | **Mission** tab: **Run task** (Scripted); while the arm moves, **Fault injection** → **Person walks in**. Then **Person leaves** + **Reset**. | "A person walks into the cell. The QNX controller checks the rest of the path every millisecond: it brakes on its own, less than a millisecond after the sensor report, and stops well clear of them. No AI, no host involved." | People protected, on QNX alone |
| **2:15–2:32** | **CPU hog at 45** → point at the **QNX control loop** histogram (open it if it is folded) | "A CPU hog at priority 45 takes all the CPU below it. The AI is cut off, so the robot stops safely, but look: the 1-millisecond control loop at priority 50 keeps its timing. That is QNX's priority scheduling." | Why QNX |
| **2:32–2:47** | **Evidence** tab (scroll slowly) | "We measured all of this. 20 AI dropouts: braking within 0.1 milliseconds of detection. 3,000 fuzzed messages: none accepted. 100 random safe moves: none wrongly rejected." | Evidence |
| **2:47–2:55** | Title card + repo URL | "Interlock RT. Let AI think. Let Interlock verify. Everything is open source." | Close |

## Tips

* **Keep cursor movement slow**; zoom in on the log line when a verdict appears.
* If the robot stops on its own during recording, the CPU is busy: stop, free the CPU, redo the take.
* Trim pauses in editing (the free Windows **Clipchamp** editor is enough). Check the final length:
  **under 3:00**.
* Upload to YouTube as **Public**, title e.g. *"Interlock RT: a QNX 8.0 safety supervisor for AI
  robots (QNX Global Hackathon 2026)"*, and paste the link into the Devpost form.
