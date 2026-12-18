// How often the camera sender sends a picture, and how large a picture it aims for (src/hooks/useHostMedia.ts).
// Run from frontend/jetkvm-ui with Node 22.21.1: node --test tests/host-camera-plan.mjs
import assert from "node:assert/strict";
import { test } from "node:test";

import { framePlan } from "../src/hooks/useHostMedia.ts";

const stream = {
  streaming: true,
  width: 1280,
  height: 720,
  fps: 30,
  maxSize: 98304,
  budget: 98304,
};
// 70% of the rate carries pictures.
const RATE = 400;
const USABLE = 280;
const WANTED = 1280 * 720 * 0.03;

test("a picture as large as the aim sets the time between pictures", () => {
  const plan = framePlan(RATE, stream, WANTED);
  assert.equal(plan.target, WANTED);
  assert.ok(Math.abs(plan.intervalMs - WANTED / USABLE) < 1e-9, `${plan.intervalMs} ms`);
});

test("a picture that needs half the bytes goes twice as often, and the aim stays", () => {
  const plan = framePlan(RATE, stream, WANTED / 2);
  assert.equal(plan.target, WANTED);
  assert.ok(Math.abs(plan.intervalMs - WANTED / 2 / USABLE) < 1e-9, `${plan.intervalMs} ms`);
});

test("a picture larger than the aim does not slow the plan below the aim's pace", () => {
  assert.equal(
    framePlan(RATE, stream, WANTED * 3).intervalMs,
    framePlan(RATE, stream, WANTED).intervalMs,
  );
});

test("the first picture is planned at the aim", () => {
  assert.deepEqual(framePlan(RATE, stream, 0), framePlan(RATE, stream, WANTED));
});

test("no more pictures than the host asked for", () => {
  assert.equal(framePlan(RATE, stream, 1000).intervalMs, 1000 / 30);
});

test("a slow link gets 5 pictures per second, with a smaller aim", () => {
  const plan = framePlan(50, stream, WANTED);
  assert.equal(plan.intervalMs, 200);
  assert.equal(plan.target, 50 * 0.7 * 200);
});

test("a fast link aims for larger pictures at the host's frame rate", () => {
  const plan = framePlan(2000, stream, 0);
  assert.equal(plan.intervalMs, 1000 / 30);
  assert.ok(Math.abs(plan.target - (2000 * 0.7 * 1000) / 30) < 1e-6, `${plan.target}`);
});

test("the aim stays under the size that the Mini can take", () => {
  assert.equal(framePlan(RATE, { ...stream, budget: 20000 }, 0).target, 20000 * 0.85);
});
