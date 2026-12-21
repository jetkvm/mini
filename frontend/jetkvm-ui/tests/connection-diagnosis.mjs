import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
const require = createRequire(new URL("../package.json", import.meta.url));
const ts = require("typescript");

const source = readFileSync(
  new URL("../src/diagnosis/diagnose.ts", import.meta.url),
  "utf8",
).replace(
  'import { m } from "@localizations/messages.js";',
  "const m = new Proxy({}, { get: (_, key) => params => (params ? [key, params] : key) });",
);
const { outputText } = ts.transpileModule(source, {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ES2022 },
});
const { AUTO_WAKE_AFTER_MS, autoWake, diagnose, forcedCaptureFits, WAIT_LIMIT_MS } = await import(
  `data:text/javascript;base64,${Buffer.from(outputText).toString("base64")}`
);

const healthy = {
  mode: "local",
  browser: "chrome",
  linux: false,
  addressIsIp: true,
  webrtcSupported: true,
  h264Supported: true,
  computerOnline: true,
  socketOpen: true,
  httpReachable: true,
  cloudOnline: null,
  answerState: "accepted",
  reachedThroughOtherAddress: null,
  selfTestConnected: null,
  selfTestH264: null,
  iceWasConnected: true,
  peerConnected: true,
  hdmiState: "ready",
  outOfRangeMode: null,
  usbState: "configured",
  edidIsDefault: true,
  force1080p60: false,
  receivingBytes: true,
  decodingFrames: true,
  codec: "H.264",
  videoPlaying: true,
  playError: null,
  msWaiting: 0,
};
const run = facts => diagnose({ ...healthy, ...facts });
const at = diagnosis => `${diagnosis.status}:${diagnosis.question ?? ""}`;

assert.equal(at(run({})), "ok:");

const brokenEverywhere = {
  socketOpen: false,
  iceWasConnected: false,
  peerConnected: false,
  hdmiState: "no_signal",
  receivingBytes: false,
};
assert.equal(at(run(brokenEverywhere)), "waiting:3", "the earliest open question is shown first");
assert.equal(at(run({ ...brokenEverywhere, msWaiting: WAIT_LIMIT_MS - 1 })), "waiting:3");
assert.equal(at(run({ ...brokenEverywhere, msWaiting: WAIT_LIMIT_MS })), "failed:3");
assert.equal(at(run({ ...brokenEverywhere, webrtcSupported: false })), "failed:1");
assert.equal(at(run({ ...brokenEverywhere, h264Supported: false })), "failed:2");

assert.equal(
  at(run({ socketOpen: false, computerOnline: false })),
  "failed:3",
  "offline fails at once",
);
assert.equal(
  at(run({ iceWasConnected: false, peerConnected: false, answerState: "rejected" })),
  "failed:4",
  "a rejected answer fails at once",
);
assert.equal(at(run({ iceWasConnected: false, peerConnected: false })), "waiting:4");

const noSignal = { hdmiState: "no_signal", msWaiting: WAIT_LIMIT_MS };
assert.equal(run({ ...noSignal, edidIsDefault: false }).steps[0].action, "restoreEdid");
assert.ok(!run(noSignal).steps.some(step => step.action === "restoreEdid"));
assert.equal(run({ ...noSignal, usbState: "suspended" }).steps[0].action, "wake");

const asleep = { ...healthy, hdmiState: "no_signal", msWaiting: AUTO_WAKE_AFTER_MS };
assert.equal(autoWake(asleep), "wake", "a computer with an active bus gets the wake");
assert.equal(autoWake({ ...asleep, usbState: "suspended" }), "wake");
assert.equal(autoWake({ ...asleep, msWaiting: WAIT_LIMIT_MS - 1 }), "wake");
assert.equal(autoWake({ ...asleep, msWaiting: WAIT_LIMIT_MS }), "never", "the card is due");
assert.equal(autoWake({ ...asleep, hdmiState: "ready" }), "never", "a signal was seen");
assert.equal(
  autoWake({ ...asleep, msWaiting: AUTO_WAKE_AFTER_MS - 1 }),
  "later",
  "an awake computer can report no signal while it finds the display",
);
assert.equal(autoWake({ ...asleep, peerConnected: false }), "later");
assert.equal(
  autoWake({ ...asleep, peerConnected: false, hdmiState: "ready" }),
  "never",
  "a signal seen before the session connects counts",
);
assert.equal(autoWake({ ...asleep, hdmiState: "connecting" }), "later");
assert.equal(autoWake({ ...asleep, hdmiState: "no_lock" }), "later");
assert.equal(
  autoWake({ ...asleep, usbState: "not attached" }),
  "later",
  "the USB state is not known yet",
);

const outOfRange = { hdmiState: "out_of_range", msWaiting: WAIT_LIMIT_MS };
assert.deepEqual(
  run({ ...outOfRange, outOfRangeMode: { width: 1280, height: 1024, fps: 60 } }).summary,
  ["diagnosis_out_of_range_summary_mode", { width: 1280, height: 1024, fps: 60 }],
  "the card names the mode that the computer sends",
);
assert.equal(run(outOfRange).summary, "diagnosis_out_of_range_summary");

const forceStep = facts =>
  run({ ...outOfRange, ...facts }).steps.some(step => step.action === "force1080p60");
const mode = (width, height, fps) => ({ outOfRangeMode: { width, height, fps } });
assert.ok(forceStep(mode(1920, 1080, 60)), "1080p60 refused while the setting is off");
assert.ok(forceStep(mode(1280, 1024, 60)), "the forced path also halves 1280x1024 at 60 Hz");
assert.ok(!forceStep({ ...mode(1920, 1080, 60), force1080p60: true }), "the setting is on");
assert.ok(!forceStep({ ...mode(1920, 1080, 60), force1080p60: null }), "the setting is unknown");
assert.ok(!forceStep(mode(2560, 1440, 60)), "larger than the capture buffers");
assert.ok(!forceStep(mode(1920, 1080, 75)), "half rate is still above the encoder");
assert.ok(!forceStep({}), "no refused mode");

function cFunction(source, signature) {
  const start = source.indexOf(signature);
  assert.ok(start >= 0, signature);
  let pos = source.indexOf("{", start) + 1;
  for (let depth = 1; depth; pos++) depth += (source[pos] === "{") - (source[pos] === "}");
  return source.slice(start, pos);
}
const firmware = name =>
  readFileSync(new URL(`../../../components/${name}`, import.meta.url), "utf8");
const video = firmware("jetkvm_video/jetkvm_video.c");
const transport = firmware("webrtc_transport/webrtc_transport.c");
const directory = mkdtempSync(join(tmpdir(), "forced-capture-"));
writeFileSync(
  join(directory, "modes.c"),
  `#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
${cFunction(video, "static uint8_t h264_nominal_fps(")}
${cFunction(video, "static uint8_t capture_frame_divisor(")}
${cFunction(video, "static uint8_t h264_mode_fps(")}
${cFunction(transport, "static bool supported_mode(")}
int main(void) {
    for (uint16_t w = 600; w <= 2000; w += 40)
        for (uint16_t h = 440; h <= 1120; h += 40)
            for (uint16_t fps = 20; fps <= 125; fps++) {
                const bool refused = !supported_mode(w, h, h264_mode_fps(w, h, fps, false));
                const bool forced = supported_mode(w, h, h264_mode_fps(w, h, fps, true));
                printf("%u %u %u %d\\n", w, h, fps, refused && forced);
            }
    return 0;
}
`,
);
execFileSync("cc", ["-std=c11", "-Wall", "-Werror", "modes.c", "-o", "modes"], { cwd: directory });
const rows = execFileSync(join(directory, "modes"), { maxBuffer: 1 << 24 })
  .toString()
  .trim()
  .split("\n");
rmSync(directory, { recursive: true });
for (const row of rows) {
  const [width, height, fps, fits] = row.split(" ").map(Number);
  assert.equal(
    forcedCaptureFits({ width, height, fps }),
    fits === 1,
    `${width}x${height}@${fps}: the UI and the firmware disagree`,
  );
}

console.log("connection diagnosis: ok");
