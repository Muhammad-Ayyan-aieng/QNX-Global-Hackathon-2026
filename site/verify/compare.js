// Compare the browser rules (site/rules.js) with the real C rules (c_oracle) on random proposals.
// usage (WSL, from site/verify):  node compare.js [count]      (builds c_oracle first, see README)
"use strict";
const { execFileSync } = require("child_process");
const path = require("path");
const R = require("../rules.js");

const N = +(process.argv[2] || 20000);
let seed = 20261129;
const rnd = () => ((seed = (seed * 1664525 + 1013904223) >>> 0) / 4294967296);
const f = Math.fround, r = (a, b) => f(a + (b - a) * rnd());
const durs = [20, 49, 50, 300, 800, 1500, 2500, 3000, 3500, 6000, 10000, 10001, 99999];

const cases = [];
for (let i = 0; i < N; i++) {
  const pos = [r(-0.5, 0.5), r(-0.5, 0.5), r(0, 0.8)];
  const tgt = [r(-0.7, 0.7), r(-0.7, 0.7), r(-0.1, 0.9)];
  const dur = rnd() < 0.7 ? Math.floor(r(50, 6000)) : durs[Math.floor(rnd() * durs.length)];
  const person = rnd() < 0.5;
  const cx = r(-0.6, 0.6), cy = r(-0.6, 0.6), h = r(0.04, 0.15);
  cases.push({ pos, tgt, dur, person, box: [f(cx - h), f(cy - h), f(cx + h), f(cy + h)] });
}
const input = cases.map((c) => [...c.pos, ...c.tgt, c.dur, c.person ? 1 : 0, ...c.box].map((v) =>
  typeof v === "number" && !Number.isInteger(v) ? v.toPrecision(9) : v).join(" ")).join("\n") + "\n";
// On Windows the Linux-built oracle runs through WSL (same folder).
const [cmd, args] = process.platform === "win32" ? ["wsl.exe", ["-e", "./c_oracle"]] : [path.join(__dirname, "c_oracle"), []];
const out = execFileSync(cmd, args, { cwd: __dirname, input, maxBuffer: 64 << 20 }).toString().trim().split("\n");

let mismatch = 0; const tally = {};
cases.forEach((c, i) => {
  // parse exactly what C parsed (9 significant digits) so both sides see identical floats
  const p = (v) => f(+(+v).toPrecision(9));
  const js = R.checkMove(R.LIMITS, c.pos.map(p), c.tgt.map(p), c.dur,
    c.person ? { min: [p(c.box[0]), p(c.box[1])], max: [p(c.box[2]), p(c.box[3])] } : null);
  const [cv, cm, cl] = out[i].split(" ");
  tally[cv] = (tally[cv] || 0) + 1;
  const same = js.verdict === cv && Math.abs(js.measured - +cm) <= 1e-6 * Math.max(1, Math.abs(+cm)) &&
               Math.abs(js.limit - +cl) <= 1e-6 * Math.max(1, Math.abs(+cl));
  if (!same && mismatch++ < 10) console.log("MISMATCH", JSON.stringify(c), "C:", out[i], "JS:", JSON.stringify(js));
});
console.log(`${N} proposals: ${N - mismatch} identical, ${mismatch} different`);
console.log("verdicts:", Object.entries(tally).sort((a, b) => b[1] - a[1]).map(([k, v]) => `${k} ${v}`).join(", "));
process.exit(mismatch ? 1 : 0);
