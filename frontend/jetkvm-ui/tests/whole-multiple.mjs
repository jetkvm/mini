import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
const require = createRequire(new URL("../package.json", import.meta.url));
const ts = require("typescript");

const { outputText } = ts.transpileModule(
  readFileSync(new URL("../src/utils/wholeMultiple.ts", import.meta.url), "utf8"),
  { compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022 } },
);
const { isWholeMultiple } = await import(
  `data:text/javascript;base64,${Buffer.from(outputText).toString("base64")}`
);

const fullHd = { width: 1920, height: 1080 };
const hd = { width: 1280, height: 720 };
const portrait = { width: 1080, height: 1920 };
const fullScreen = (video, width, height, devicePixelRatio) => {
  const box = { width: width / devicePixelRatio, height: height / devicePixelRatio };
  const rounded = { width: Math.round(box.width), height: Math.round(box.height) };
  const exact = isWholeMultiple(video, box, devicePixelRatio);
  assert.equal(
    isWholeMultiple(video, rounded, devicePixelRatio),
    exact,
    "rounding changes nothing",
  );
  return exact;
};

for (const scaling of [1, 1.25, 1.5, 1.75, 2, 2.25, 2.5, 2.75, 3]) {
  assert.ok(fullScreen(fullHd, 3840, 2160, scaling), `4K at ${100 * scaling}%`);
}
assert.ok(fullScreen(fullHd, 3840, 2400, 2), "bars above and below");
assert.ok(fullScreen(hd, 2560, 1440, 1), "720p on 1440p");
assert.ok(fullScreen(hd, 3840, 2160, 1.5), "three times the size");
assert.ok(fullScreen(portrait, 5120, 3840, 1), "bars left and right");

const wxga = { width: 1366, height: 768 };
assert.ok(fullScreen(wxga, 2732, 2048, 1.6), "rounded by exactly half a CSS pixel");
assert.ok(
  isWholeMultiple(wxga, { width: 1708, height: 1280 }, Math.fround(1.6)),
  "the same with the pixel ratio that Chrome reports",
);

assert.ok(!fullScreen(fullHd, 2560, 1440, 1), "1.33 times the size");
assert.ok(!fullScreen(fullHd, 2880, 1800, 2), "1.5 times the size");
assert.ok(!fullScreen(fullHd, 5120, 2880, 2), "2.67 times the size");
assert.ok(!fullScreen(fullHd, 3836, 2160, 1), "four pixels short");
assert.ok(!fullScreen(portrait, 5120, 3841, 1), "one pixel too tall");
assert.ok(!fullScreen(fullHd, 1920, 1080, 1), "its own size needs no scaling");
assert.ok(!fullScreen(fullHd, 960, 540, 1), "half the size");
assert.ok(!isWholeMultiple({ width: 0, height: 0 }, fullHd, 1), "no video yet");
assert.ok(!isWholeMultiple(fullHd, { width: 0, height: 0 }, 1), "not laid out yet");

console.log("whole multiple: OK (whole multiples at each display scaling, other sizes, no size)");
