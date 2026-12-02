#!/usr/bin/env node
// One measurement of the Mini's picture under a sprite load.
//
//   node tools/sprites/sprites.mjs <mini url> <ssh login of its host> <mode> <sprites> [qpMax] [rateKbps]
//
// mode is the host's display mode, as 1280x720@60. sprites is the load.
// qpMax and rateKbps are the encoder toggles of a bench build
// (CONFIG_JETKVM_VIDEO_TUNING); 0 is the firmware's value. Prints one JSON
// line and writes text-<mode>-<sprites>-<qpMax>-<rateKbps>.png: the static
// text beside the sprites, at the stream's own pixels. SPRITES_FRAME=1 also
// writes the full frame.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const require = createRequire(path.join(here, "..", "..", "frontend", "jetkvm-ui", "node_modules") + path.sep);
const { chromium } = require("playwright-core");

const args = process.argv.slice(2);
const [MINI, HOST, mode, sprites, qpMax = "0", rateKbps = "0"] = args;
const size = mode?.match(/^(\d+)x(\d+)@(\d+)$/)?.slice(1);
if (args.length < 4 || args.length > 6 || !URL.canParse(MINI) || !HOST || !size ||
    ![sprites, qpMax, rateKbps].every(value => /^\d+$/.test(value)) || Number(qpMax) > 51) {
  console.error("usage: sprites.mjs <mini url> <ssh login of its host> <width>x<height>@<hz> <sprites> [qpMax 0-51] [rateKbps]");
  process.exit(2);
}
const [width, height, hz] = size.map(Number);
const tuning = { qpMax: Number(qpMax), rateKbps: Number(rateKbps) };
const SECONDS = 15;
const SSH = ["-o", "BatchMode=yes"];

const host = (...args) =>
  execFileSync("ssh", [...SSH, HOST, "jetkvm-sprites/host.sh", ...args], { encoding: "utf8" }).trim();
const hostCount = () => {
  const m = host("count").match(/frames=(\d+) late=(\d+) size=(\S+)/);
  if (m?.[3] !== `${width}x${height}`) throw new Error(`the page does not fill the ${mode} screen: "${m?.[0] ?? "not started"}"`);
  return { frames: Number(m[1]), late: Number(m[2]) };
};
const mini = async (query = "") => {
  const response = await fetch(new URL(`/webrtc/stats?bitrate=1${query}`, MINI));
  if (!response.ok) throw new Error(`/webrtc/stats${query}: ${response.status} ${await response.text()}`);
  return response.json();
};
const setTuning = async wanted => {
  const active = (await mini(`&qpMax=${wanted.qpMax}&rateKbps=${wanted.rateKbps}`)).videoTuning;
  if (active?.qpMax !== wanted.qpMax || active?.rateKbps !== wanted.rateKbps) {
    throw new Error(`the Mini reports videoTuning ${JSON.stringify(active)} after it was set to ${JSON.stringify(wanted)}`);
  }
};

const found = await mini();
if (typeof found.videoEncode?.qpX100Sum !== "number") {
  throw new Error("the Mini's firmware has no QP counters in videoEncode");
}
const tunable = "videoTuning" in found;
if (!tunable && (tuning.qpMax || tuning.rateKbps)) {
  throw new Error("the Mini's firmware has no encoder toggles: build it with CONFIG_JETKVM_VIDEO_TUNING (a bench build)");
}
execFileSync("ssh", [...SSH, HOST, "mkdir -p jetkvm-sprites"]);
execFileSync("scp", ["-q", ...SSH, path.join(here, "host.sh"), path.join(here, "sprites.html"), `${HOST}:jetkvm-sprites/`]);
const modeFound = host("mode", ...size);
let browser;
try {
  if (tunable) await setTuning(tuning);
  for (let i = 0; host("mode") !== size.join(" "); i++) {
    if (i === 20) throw new Error(`the host did not change to ${mode}`);
    await new Promise(r => setTimeout(r, 500));
  }
  host("show", sprites, String(hz));
  browser = await chromium.launch({ headless: true, channel: "chrome" });
  const page = await browser.newPage();
  await page.goto(MINI, { waitUntil: "domcontentloaded" });
  await page.waitForFunction(
    () => window.__kvmTestHooks?.isWebRTCConnected?.() && window.__kvmTestHooks?.isVideoStreamActive?.(),
    null, { timeout: 60000 });
  await page.waitForTimeout(8000);
  const browserStats = () => page.evaluate(() => window.__kvmTestHooks.getInboundVideoStats());
  const quality = await page.evaluate(() => new Promise(resolve =>
    window.__kvmTestHooks.sendJsonRpc("getStreamQualityFactor", {}, r => resolve(r.result ?? r.error?.message))));
  const a = { mini: await mini(), browser: await browserStats(), host: hostCount() };
  await page.waitForTimeout(SECONDS * 1000);
  const b = { mini: await mini(), browser: await browserStats(), host: hostCount() };
  const [text, frame] = await page.evaluate(([w, h]) => Promise.all([
    window.__kvmTestHooks.captureVideoRegion(0, 0, 250, 450),
    w && window.__kvmTestHooks.captureVideoRegion(0, 0, w, h)]), [process.env.SPRITES_FRAME ? width : 0, height]);
  fs.writeFileSync(`text-${mode}-${sprites}-${qpMax}-${rateKbps}.png`, Buffer.from(text.split(",")[1], "base64"));
  if (frame) fs.writeFileSync(`frame-${mode}-${sprites}-${qpMax}-${rateKbps}.png`, Buffer.from(frame.split(",")[1], "base64"));

  const seconds = (b.browser.timestamp - a.browser.timestamp) / 1000;
  const encoded = k => b.mini.videoEncode[k] - a.mini.videoEncode[k];
  const hostFrames = b.host.frames - a.host.frames, hostLate = b.host.late - a.host.late;
  const frames = encoded("pFrames") + encoded("idrFrames");
  console.log(JSON.stringify({
    mode, sprites: Number(sprites), ...tuning,
    targetKbps: Math.round(b.mini.videoTargetBitrate / 1000),
    sentKbps: Math.round((b.browser.bytesReceived - a.browser.bytesReceived) * 8 / seconds / 1000),
    encodedFps: +(frames / seconds).toFixed(1),
    shownFps: +((b.browser.framesDecoded - a.browser.framesDecoded) / seconds).toFixed(1),
    slotDrops: b.mini.accessUnitsNoSlot - a.mini.accessUnitsNoSlot,
    freezes: b.browser.freezeCount - a.browser.freezeCount,
    meanQp: +(encoded("qpX100Sum") / 100 / frames).toFixed(1),
    coarseShare: +(encoded("coarseFrames") / frames).toFixed(2),
    quality, lossPermille: b.mini.videoBitrateLossPermille, reason: b.mini.videoBitrateReason,
    // The page counts frames in steps of 30.
    valid: hostLate * 100 <= hostFrames && hostFrames / seconds > hz * 0.93 &&
      b.mini.width === width && b.mini.height === height && b.mini.fps === hz,
    hostLate,
  }));
} finally {
  for (const step of [
    () => browser?.close(),
    () => tunable && setTuning({ qpMax: 0, rateKbps: 0 }),
    () => host("close"),
    () => host("mode", ...modeFound.split(" ")),
  ]) {
    try {
      await step();
    } catch (e) {
      console.error(`cleanup: ${e.message}`);
      process.exitCode = 1;
    }
  }
}
