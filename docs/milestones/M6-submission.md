# M6: Submission

**Status:** Planned, December 10–15, 2026 (deadline **Dec 15, 7:00 pm GMT**; we aim to submit by noon GMT)

## 1. Summary

Package Interlock RT so judges can understand it in three minutes, verify that it really runs
on QNX 8.0, and reproduce it from the repository.

## 2. Submission checklist

Every item comes from the hackathon's official rules.

| Requirement | Plan | Status |
|---|---|---|
| Public GitHub repository | Switch the repo from private to public | ☐ |
| Open-source license detected in the GitHub **About** section | MIT `LICENSE` at the repo root, already present | ✅ file present, ☐ verify on GitHub |
| Repo created during the submission period (Nov 2 – Dec 15) | Created November 2026 | ✅ |
| All source code, assets, and build and run instructions | README + [QNX setup guide](../qnx_setup.md) | ✅ in progress |
| Proof it really builds and runs on QNX 8.0, not just named in the README | `qcc` Makefile, QNX APIs, `pidin` output, target logs, video | ✅ in progress |
| Build and run instructions name the QNX version, the target and the toolchain | "QNX SDP 8.0, x86_64 QEMU via mkqnximage, qcc gcc_ntox86_64" | ✅ |
| Text description of features and functionality | Devpost text, drafted from these docs | ☐ |
| Description names the files and functions that use QNX | "Where QNX is used" table in the README | ✅ |
| Demo video under 3 minutes, public on YouTube, no copyrighted music or third-party trademarks | [Script](../video_script.md) ✅ · recording ☐ |
| One category selected | **Robotics & Medical** | ☐ |
| Optional: Best Codelab / Tutorial bonus | [codelab/](../../codelab/README.md): *QNX 8.0 on Windows: from zero to real-time message passing*, every step run on the target | ✅ written · URL goes in the Devpost codelab field |

## 3. Video plan (under 3:00)

The full shot list with narration and a pre-recording checklist is in
**[video_script.md](../video_script.md)**. One command prepares everything on recording day
(starts the VM if needed, deploys fresh, starts Studio on http://localhost:8090): `bash scripts/demo_prep.sh` (about 1 minute).

| Time | Content |
|---|---|
| 0:00–0:35 | The problem, and the architecture: AI proposes, QNX decides |
| 0:35–0:55 | Proof it is QNX 8.0: `uname`, `pidin` priorities, `cat /dev/interlock` |
| 0:55–1:25 | Mission in Studio: unsafe moves rejected with reasons, planner re-plans |
| 1:25–2:00 | Faults: AI goes silent, second program, validator killed (all fail safe) |
| 2:00–2:15 | A person walks in: the QNX controller brakes on its own (M7) |
| 2:15–2:32 | CPU hog at priority 45: the 1 kHz loop at 50 keeps its timing |
| 2:32–2:55 | Recorded evidence, close |

## 4. Codelab (bonus prize)

Working title: *"QNX 8.0 on Windows: from zero to a message-passing service in QEMU."*
Source material: the [QNX setup guide](../qnx_setup.md) and [M0](M0-environment.md), including
the real problems we hit (DNS, Phantom Install, license deployment, bridge networking, SSH key
images, sftp overwrite).

## 5. Final checks (the day before)

* Clone the public repo into a fresh folder and follow the README exactly.
* Check every link in the README and in `docs/`.
* Watch the video once as a stranger: is the QNX part obvious?
* Submit early, then fix only if something is broken.
