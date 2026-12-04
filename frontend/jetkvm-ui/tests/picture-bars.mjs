// The black bars of a mirrored screen (src/utils/pictureBars.ts).
// Run from frontend/jetkvm-ui with Node 22.21.1: node --test tests/picture-bars.mjs
import assert from "node:assert/strict";
import { test } from "node:test";
import {
  FULL_PICTURE,
  inArea,
  litPart,
  nextScreen,
  NO_SCREEN,
  screenArea,
} from "../src/utils/pictureBars.ts";

const W = 640;
const HD = 16 / 9;

// A picture that is black, with noise, around the lit part [x0, x1) by [y0, y1).
function picture(aspect, x0, x1, y0, y1) {
  const height = Math.round(W / aspect);
  const rgba = new Uint8ClampedArray(W * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < W; x++) {
      const lit = x >= x0 && x < x1 && y >= y0 && y < y1;
      rgba.set([lit ? 180 : (x + y) % 9, 0, 0, 255], (y * W + x) * 4);
    }
  }
  return litPart(rgba, W, height);
}

// A mirrored screen of that shape, as the device draws it: centered, and as
// large as fits. `inset` leaves that much of it black at all four sides.
function mirrored(shape, aspect = HD, inset = 0) {
  const height = Math.round(W / aspect);
  const w = shape < aspect ? height * shape : W;
  const h = shape < aspect ? height : W / shape;
  const [x, y] = [(W - w) / 2 + w * inset, (height - h) / 2 + h * inset];
  return picture(aspect, Math.round(x), Math.round(W - x), Math.round(y), Math.round(height - y));
}

// A black app: nothing but a status bar, 2 % away from the sides.
function blackApp(shape, aspect = HD) {
  const lit = mirrored(shape, aspect, 0.02);
  return { ...lit, height: 1 - 0.01, exact: false };
}

const see = (state, lit, aspect = HD, times = 2) => {
  for (let i = 0; i < times; i++) state = nextScreen(state, lit, aspect);
  return state;
};
function assertScreen(state, shape, aspect = HD, within = 0.005) {
  const found = screenArea(state.shape, aspect);
  const expected = screenArea(shape, aspect);
  for (const side of Object.keys(expected)) {
    assert.ok(
      Math.abs(found[side] - expected[side]) <= within,
      `${side}: ${found[side]} is not near ${expected[side]}`,
    );
  }
}

// iPads, iPhones, Android tablets and phones, foldables, and shapes of none.
const SIZES = {
  "iPad 4:3": 4 / 3,
  "iPad Pro 11": 2388 / 1668,
  "iPad Air 11": 2360 / 1640,
  "iPad mini": 2266 / 1488,
  iPhone: 2532 / 1170,
  "tablet 16:10": 1.6,
  "phone 20:9": 20 / 9,
  foldable: 1.2,
  square: 1,
  odd: 1.87,
};
const PICTURES = { "16:9": HD, "16:10": 1.6, "4:3": 4 / 3, "21:9": 21 / 9 };

for (const [size, shape] of Object.entries(SIZES)) {
  for (const [name, aspect] of Object.entries(PICTURES)) {
    test(`${size} in a ${name} picture, and turned both ways`, () => {
      let state = see(NO_SCREEN, mirrored(shape, aspect), aspect);
      assertScreen(state, shape, aspect);
      state = see(state, mirrored(1 / shape, aspect), aspect);
      assertScreen(state, 1 / shape, aspect);
      state = see(state, mirrored(shape, aspect), aspect);
      assertScreen(state, shape, aspect);
    });
  }
}

test("the first picture can be the upright one", () => {
  let state = see(NO_SCREEN, mirrored(3 / 4));
  assertScreen(state, 3 / 4);
  state = see(state, mirrored(4 / 3));
  assertScreen(state, 4 / 3);
});

test("positions in the area", () => {
  // An 11 inch iPad fills columns 124 to 1155 of a 1280x720 picture.
  const area = screenArea(see(NO_SCREEN, picture(HD, 62, 578, 0, 360)).shape, HD);
  assert.ok(Math.abs(area.left - 124 / 1280) < 0.001);
  const center = inArea(area, 0.5, 0.5).map(value => Math.round(value * 1e6) / 1e6);
  assert.deepEqual(center, [0.5, 0.5]);
  assert.deepEqual(inArea(area, area.left, 0), [0, 0]);
  assert.deepEqual(inArea(area, 0, 1), [0, 1]);
});

test("a black app does not shrink a known screen", () => {
  for (const shape of [1.43, 1.27]) {
    const state = see(see(NO_SCREEN, mirrored(shape)), blackApp(shape), HD, 60);
    assertScreen(state, shape);
  }
});

test("a photo with bars of its own does not shrink a known screen", () => {
  const state = see(NO_SCREEN, mirrored(1.43));
  assertScreen(see(state, mirrored(0.75), HD, 60), 1.43);
  assertScreen(see(state, mirrored(1.1), HD, 60), 1.43);
  assertScreen(see(state, picture(HD, 270, 370, 100, 260), HD, 60), 1.43);
});

test("a turn while a black app is in front", () => {
  const state = see(see(NO_SCREEN, mirrored(1.43)), blackApp(1 / 1.43));
  assertScreen(state, 1 / 1.43);
});

test("a black app first: the screen that fits, then the exact one", () => {
  let state = see(NO_SCREEN, blackApp(2388 / 1668));
  assertScreen(state, 2388 / 1668, HD, 0.02);
  state = see(state, mirrored(2388 / 1668));
  assertScreen(state, 2388 / 1668, HD, 0.002);
});

test("a wrong start is corrected by the first picture that is lit outside", () => {
  let state = see(NO_SCREEN, mirrored(0.75));
  state = see(state, mirrored(1.43));
  assertScreen(state, 1.43);
});

test("one picture of the turn's animation changes nothing", () => {
  const state = see(NO_SCREEN, mirrored(1.43));
  assertScreen(see(state, mirrored(1.7), HD, 1), 1.43);
});

test("another device after the signal came back", () => {
  let state = see(NO_SCREEN, mirrored(1.6));
  assertScreen(see(state, mirrored(1.43), HD, 10), 1.6);
  state = see({ ...state, fresh: true, last: null }, mirrored(1.43));
  assertScreen(state, 1.43);
});

test("nothing known from a black picture or from content that fills no screen", () => {
  assert.equal(litPart(new Uint8ClampedArray(W * 360 * 4), W, 360), null);
  let state = see(NO_SCREEN, null);
  state = see(state, picture(HD, 270, 370, 100, 260));
  assert.deepEqual(screenArea(state.shape, HD), FULL_PICTURE);
});
