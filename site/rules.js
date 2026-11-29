// Interlock RT movement rules, ported line by line from qnx/src/interlock_rules.c (check_move and
// its helpers) for the browser playground. Arithmetic is done in 32-bit floats (Math.fround), like
// the C code. site/verify/ checks this port against the C code on 20,000 random proposals.
// The real system runs these rules on QNX 8.0; this copy only explains them.
"use strict";
(function (root) {
  const f = Math.fround;

  const LIMITS = {
    workspace: { min: [-0.5, -0.5, 0.0].map(f), max: [0.5, 0.5, 0.8].map(f) },
    keepout: { min: [0.2, -0.1, 0.0].map(f), max: [0.5, 0.1, 0.8].map(f) },
    keepoutEnabled: true,
    maxVelocity: f(0.5),
    maxAccel: f(1.0),
    minDurationMs: 50,
    maxDurationMs: 10000,
    personReaction: f(0.1),
    personClearance: f(0.1),
  };

  function separation(lim, speed) {
    const v = speed > 0 ? f(speed) : f(0);
    return f(f(f(v * lim.personReaction) + f(f(v * v) / f(f(2) * lim.maxAccel))) + lim.personClearance);
  }

  function segmentHitsBox(p0, p1, box) {
    let tmin = f(0), tmax = f(1);
    for (let i = 0; i < 3; i++) {
      const d = f(p1[i] - p0[i]);
      if (Math.abs(d) < f(1e-9)) {
        if (p0[i] < box.min[i] || p0[i] > box.max[i]) return false;
      } else {
        let t1 = f(f(box.min[i] - p0[i]) / d);
        let t2 = f(f(box.max[i] - p0[i]) / d);
        if (t1 > t2) { const tmp = t1; t1 = t2; t2 = tmp; }
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
      }
    }
    return true;
  }

  function pathNearPerson(p0, p1, person, distance) {
    const grown = {
      min: [f(person.min[0] - distance), f(person.min[1] - distance), f(-1e6)],
      max: [f(person.max[0] + distance), f(person.max[1] + distance), f(1e6)],
    };
    return segmentHitsBox(p0, p1, grown);
  }

  function outsideDistance(p, box) {
    let worst = f(0);
    for (let i = 0; i < 3; i++) {
      let excess = f(0);
      if (p[i] < box.min[i]) excess = f(box.min[i] - p[i]);
      if (p[i] > box.max[i]) excess = f(p[i] - box.max[i]);
      if (excess > worst) worst = excess;
    }
    return worst;
  }

  // position, target: [x, y, z] in metres; durationMs: integer; person: null or {min:[x,y], max:[x,y]}
  function checkMove(lim, position, target, durationMs, person) {
    const pos = position.map(f), tgt = target.map(f);
    if (!tgt.every(Number.isFinite)) return { verdict: "REJECT_MALFORMED", measured: 0, limit: 0 };
    if (durationMs < lim.minDurationMs || durationMs > lim.maxDurationMs) {
      return { verdict: "REJECT_DURATION", measured: f(durationMs),
               limit: f(durationMs < lim.minDurationMs ? lim.minDurationMs : lim.maxDurationMs) };
    }
    const out = outsideDistance(tgt, lim.workspace);
    if (out > 0) return { verdict: "REJECT_WORKSPACE", measured: out, limit: 0 };
    if (lim.keepoutEnabled && segmentHitsBox(pos, tgt, lim.keepout)) {
      return { verdict: "REJECT_KEEPOUT", measured: 1, limit: 0 };
    }
    let d2 = f(0);
    for (let i = 0; i < 3; i++) { const delta = f(tgt[i] - pos[i]); d2 = f(d2 + f(delta * delta)); }
    const d = f(Math.sqrt(d2));
    const t = f(f(durationMs) / f(1000));
    const vPeak = f(f(f(2) * d) / t);
    const aPeak = f(f(f(4) * d) / f(t * t));
    if (vPeak > lim.maxVelocity) return { verdict: "REJECT_VELOCITY", measured: vPeak, limit: lim.maxVelocity };
    if (aPeak > lim.maxAccel) return { verdict: "REJECT_ACCEL", measured: aPeak, limit: lim.maxAccel };
    if (person) {
      const box = { min: person.min.map(f), max: person.max.map(f) };
      const sep = separation(lim, vPeak);
      if (pathNearPerson(pos, tgt, box, sep)) {
        return { verdict: "REJECT_PERSON", measured: sep, limit: lim.personClearance };
      }
    }
    return { verdict: "ACCEPT", measured: vPeak, limit: lim.maxVelocity, peakAccel: aPeak };
  }

  const api = { LIMITS, checkMove, separation, segmentHitsBox, pathNearPerson };
  if (typeof module !== "undefined" && module.exports) module.exports = api; else root.InterlockRules = api;
})(this);
