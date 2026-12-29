// Tests of static/analysis.js. Run with: node --test analysis_test.js
"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const analysis = require("./static/analysis.js");

function close(value, wanted, tolerance) {
  assert.ok(Math.abs(value - wanted) <= tolerance, `${value} is not ${wanted} ± ${tolerance}`);
}

// The same random numbers every time ("mulberry32").
function generator(seed) {
  return () => {
    seed = (seed + 0x6D2B79F5) | 0;
    let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return (((t ^ (t >>> 14)) >>> 0) + 0.5) / 4294967296;
  };
}
function normal(random) {
  return Math.sqrt(-2 * Math.log(random())) * Math.cos(2 * Math.PI * random());
}
function poisson(random, mean) {
  if (mean > 50) return Math.max(0, Math.round(mean + Math.sqrt(mean) * normal(random)));
  let n = 0;
  for (let p = random(); p > Math.exp(-mean); p *= random()) ++n;
  return n;
}

const step = 0.08;
// A pulse with a height of 1000 at sample 2000, on a baseline of 500.
function pulse(tau) {
  return Array.from({ length: 8192 }, (_, i) => 500 + (i >= 2000 ? 1000 * Math.exp(-(i - 2000) * step / tau) : 0));
}

test("the trigger filter gives the height of a step in ADC units", () => {
  const trace = Array.from({ length: 200 }, (_, i) => (i < 100 ? 10 : 60));
  const filter = analysis.triggerFilter(trace, 0.01, 0.1, 0.05); // 10 and 5 samples
  assert.ok(Number.isNaN(filter[23]));
  assert.equal(filter[24], 0);
  assert.equal(filter[99], 0);
  assert.equal(filter[104], 25); // 5 of 10 samples are after the step
  for (let i = 109; i <= 114; ++i) assert.equal(filter[i], 50); // flat top
  assert.equal(filter[119], 25);
  assert.equal(filter[150], 0);
});

test("the CFD crosses zero at the same place for all heights", () => {
  const crossing = height => {
    const trace = Array.from({ length: 400 }, (_, i) => height * Math.min(Math.max((i - 200) / 20, 0), 1));
    const values = analysis.cfd(analysis.triggerFilter(trace, 1, 10, 0), 1, 8, 4);
    let i = values.indexOf(Math.max(...values.slice(30)));
    while (values[i] > 0) ++i;
    return i;
  };
  assert.equal(crossing(100), crossing(5000));
});

test("the energy filter gives the height of a decaying pulse", () => {
  const flatTop = tau => analysis.energyFilter(pulse(50), step, 8, 2, tau).slice(2100, 2125); // rise 100, gap 25
  for (const value of flatTop(50)) close(value, 1000, 1e-6);
  const wrong = flatTop(30); // the top is not flat if tau is wrong
  assert.ok(Math.max(...wrong) - Math.min(...wrong) > 5);
  assert.ok(analysis.energyFilter([1, 2, 3], step, 8, 2, 50).every(Number.isNaN));
});

test("the analysis finds triggers and their heights", () => {
  const parameters = { TRIGGER_RISETIME: 0.4, TRIGGER_FLATTOP: 0.08, TRIGGER_THRESHOLD: 100, CFDDelay: 0.16, CFDScale: 0,
    ENERGY_RISETIME: 8, ENERGY_FLATTOP: 2, TAU: 50 };
  const result = analysis.analyze(pulse(50), step, parameters);
  assert.deepEqual(result.triggers, [2000]);
  close(result.heights[0], 1000, 1);
  assert.deepEqual(result.warnings, []);
  assert.equal(analysis.analyze(pulse(50), step, { ...parameters, TRIGGER_THRESHOLD: 5000 }).triggers.length, 0);
  assert.match(analysis.analyze(pulse(50).slice(0, 100), step, parameters).warnings[0], /too short/);
  assert.match(analysis.analyze(pulse(50), step, { ...parameters, TRIGGER_RISETIME: 0.1 }).warnings[0], /trigger filter/);
});

test("the decay time is found from a noisy trace", () => {
  const random = generator(1);
  for (const sign of [1, -1]) {
    const y = pulse(50).slice(2000, 4000).map(v => 500 + sign * (v - 500) + 3 * normal(random));
    const x = y.map((_, i) => 160 + i * step);
    const result = analysis.fit("exponential", x, y);
    close(result.values[1], 50, 4 * result.errors[1]);
    assert.ok(result.errors[1] < 0.5 && result.errors[1] > 0.01, `error ${result.errors[1]}`);
    close(result.values[0], sign * 1000, 5 * result.errors[0]);
    close(result.values[2], 500, 5 * result.errors[2]);
  }
});

test("a peak in a histogram is found, with the right errors", () => {
  const random = generator(2);
  const truth = [40, 6662, 10, 12, -0.02];
  const x = Array.from({ length: 160 }, (_, i) => 6582.5 + i);
  const middle = (x[0] + x[159]) / 2;
  const pulls = [];
  for (let run = 0; run < 200; ++run) {
    const y = x.map(v => poisson(random, truth[0] * Math.exp(-((v - truth[1]) ** 2) / 200) + truth[3] + truth[4] * (v - middle)));
    const result = analysis.fit("gauss1", x, y, { counts: true });
    pulls.push(result.values.map((v, i) => (v - truth[i]) / result.errors[i]));
    assert.equal(result.freedom, 155);
  }
  // Without a bias and with correct errors, these have mean 0 and width 1.
  for (let i = 0; i < 5; ++i) {
    const mean = pulls.reduce((s, p) => s + p[i], 0) / pulls.length;
    const width = Math.sqrt(pulls.reduce((s, p) => s + (p[i] - mean) ** 2, 0) / pulls.length);
    close(mean, 0, 0.3);
    close(width, 1, 0.2);
  }
});

test("few counts, a parabola and own start values", () => {
  const random = generator(3);
  const x = Array.from({ length: 100 }, (_, i) => i + 0.5);
  let y = x.map(v => poisson(random, 3 * Math.exp(-((v - 50) ** 2) / 50)));
  close(analysis.fit("gauss", x, y, { counts: true }).values[1], 50, 3);
  y = x.map(v => 500 * Math.exp(-((v - 40) ** 2) / 32) + 100 + (v - 50) + 0.05 * (v - 50) ** 2);
  const result = analysis.fit("gauss2", x, y, { start: [NaN, 45, -5, NaN, NaN, NaN] });
  [500, 40, 4, 100, 1, 0.05].forEach((v, i) => close(result.values[i], v, 1e-3));
  close(result.at(40), 500 + 100 - 10 + 5, 1e-3);
});

test("a fit that cannot work says so", () => {
  assert.throws(() => analysis.fit("gauss", [1, 2], [1, 2]), /too few/);
  assert.throws(() => analysis.fit("exponential", [1, 2, 3, 4, 5], [7, 7, 7, 7, 7]), /all the same/);
});

test("values are counted in bins", () => {
  assert.deepEqual(analysis.histogram([-0.5, 0, 0.9, 2], 1), { x: [-0.5, 0.5, 1.5, 2.5], y: [1, 2, 0, 1] });
});
