# How the browser demo is kept honest

The [browser demo](https://muhammad-ayyan-aieng.github.io/QNX-Global-Hackathon-2026/) has two parts.
Neither runs QNX in your browser. Each says so on the page.

## Replay from QNX

[`../data/sessions.json`](../data/sessions.json) holds every event Interlock Studio received from
the QNX 8.0 target (QEMU/KVM) during seven scenarios. It includes telemetry at 25 Hz, verdicts with
their on-target check times, fault results and the control-loop histogram. The page plays these
events back with their recorded timing. Nothing is edited or synthesized.

Recorded with [`record_sessions.py`](record_sessions.py), with Studio running against the target:

```bash
python3 host/studio.py <qnx-ip> --port 8090 &
python3 site/verify/record_sessions.py --studio http://127.0.0.1:8090 --ollama
```

The local-AI recording shows one real side effect of running the model on the same laptop. The busy
CPU starved the QNX virtual machine once, and the controller stopped the robot safely
(`ENABLE_TIMEOUT`). The page explains this.

## Try the rules

[`../rules.js`](../rules.js) is a line-by-line port of `check_move()` and its helpers from
[`qnx/src/interlock_rules.c`](../../qnx/src/interlock_rules.c), in 32-bit floats like the C code.
[`compare.js`](compare.js) runs 20,000 random proposals through both and requires identical
results. The proposals cover every movement verdict, including the person rule.
[`c_oracle.c`](c_oracle.c) compiles the real C file into the comparison. The Pages workflow runs this
check before every deployment.

```bash
gcc -O2 -Iqnx/include site/verify/c_oracle.c qnx/src/interlock_crc32.c \
    qnx/src/interlock_freshness.c -lm -o site/verify/c_oracle
node site/verify/compare.js 20000      # 20000 proposals: 20000 identical, 0 different
```

Motion, braking and the in-motion person check are simulated in the browser to show what the QNX
controller does. They carry no QNX timing.
