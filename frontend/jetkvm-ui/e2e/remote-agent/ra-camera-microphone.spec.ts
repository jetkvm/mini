import * as fs from "fs";
import * as os from "os";
import * as path from "path";

import type { Page } from "@playwright/test";

import { callJsonRpc, ensureNoPasswordViaAPI, waitForWebRTCReady } from "../helpers";
import {
  captureHardwareState,
  configureTestUSB,
  restoreHardwareState,
  type HardwareState,
} from "../helpers/hardware-state";
import { test, expect } from "../helpers/test";
import { waitForAudioStream } from "../helpers/video";
import {
  createRemoteAgent,
  skipWithoutRemoteHost,
  type CameraCaptureRequest,
  type CameraCaptureResult,
} from "./remote-agent";

const agent = createRemoteAgent();
const origin = process.env.JETKVM_URL ? new URL(process.env.JETKVM_URL).origin : "";

const GREEN = { r: 48, g: 192, b: 97, y: 135, u: 108, v: 72 };
const COLOR_TOLERANCE = 16;
const TONE_HZ = 1000;
const TONE_PEAK = 8000;
const TONE_DB = 20 * Math.log10(TONE_PEAK / 32768);

const mediaDir = fs.mkdtempSync(path.join(os.tmpdir(), "jetkvm-host-media-"));
const videoFile = path.join(mediaDir, "green.y4m");
const audioFile = path.join(mediaDir, "tone.wav");

function writeSolidY4M(file: string, width: number, height: number, frames: number) {
  const header = Buffer.from(`YUV4MPEG2 W${width} H${height} F30:1 Ip A1:1 C420jpeg\n`);
  const luma = width * height;
  const frame = Buffer.alloc(6 + luma + luma / 2);
  frame.write("FRAME\n");
  frame.fill(GREEN.y, 6, 6 + luma);
  frame.fill(GREEN.u, 6 + luma, 6 + luma + luma / 4);
  frame.fill(GREEN.v, 6 + luma + luma / 4);
  fs.writeFileSync(file, Buffer.concat([header, ...Array<Buffer>(frames).fill(frame)]));
}

function writeToneWAV(file: string, seconds: number) {
  const rate = 48000;
  const samples = rate * seconds;
  const wav = Buffer.alloc(44 + samples * 2);
  wav.write("RIFF", 0);
  wav.writeUInt32LE(36 + samples * 2, 4);
  wav.write("WAVEfmt ", 8);
  wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20);
  wav.writeUInt16LE(1, 22);
  wav.writeUInt32LE(rate, 24);
  wav.writeUInt32LE(rate * 2, 28);
  wav.writeUInt16LE(2, 32);
  wav.writeUInt16LE(16, 34);
  wav.write("data", 36);
  wav.writeUInt32LE(samples * 2, 40);
  for (let i = 0; i < samples; i++) {
    wav.writeInt16LE(
      Math.round(TONE_PEAK * Math.sin((2 * Math.PI * TONE_HZ * i) / rate)),
      44 + i * 2,
    );
  }
  fs.writeFileSync(file, wav);
}

writeSolidY4M(videoFile, 640, 480, 30);
writeToneWAV(audioFile, 5);

test.use({
  channel: "chromium",
  launchOptions: {
    args: [
      "--use-fake-ui-for-media-stream",
      "--use-fake-device-for-media-stream",
      `--use-file-for-fake-video-capture=${videoFile}`,
      `--use-file-for-fake-audio-capture=${audioFile}`,
      `--unsafely-treat-insecure-origin-as-secure=${origin}`,
    ],
  },
});

test.describe.configure({ mode: "serial" });

let originalHardware: HardwareState | undefined;

async function setDevices(page: Page, devices: Record<string, boolean>) {
  const current = (await callJsonRpc(page, "getUsbDevices")) as Record<string, boolean>;
  await callJsonRpc(page, "setUsbDevices", { devices: { ...current, ...devices } });
}

async function waitForCamera(present: boolean, timeoutMs = 20_000) {
  await expect
    .poll(
      async () => {
        try {
          const c = await agent!.captureCamera({ width: 640, height: 480, fps: 30, seconds: 0.5 });
          return c.device !== "";
        } catch {
          return false;
        }
      },
      { timeout: timeoutMs, intervals: [1_000] },
    )
    .toBe(present);
}

interface CameraState {
  active: boolean;
  streaming: boolean;
  received: number;
  rejected: number;
}

interface MicrophoneState {
  hostListening: boolean;
  packets: number;
  underruns: number;
  decodeErrors: number;
}

const cameraState = async (page: Page) =>
  (await callJsonRpc(page, "getCameraState")) as CameraState;
const microphoneState = async (page: Page) =>
  (await callJsonRpc(page, "getMicrophoneState")) as MicrophoneState;

async function openSession(page: Page) {
  // The browser's voice processing changes a test tone.
  await page.addInitScript(() => {
    const original = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
    navigator.mediaDevices.getUserMedia = constraints => {
      if (constraints?.audio) {
        const audio = typeof constraints.audio === "object" ? constraints.audio : {};
        constraints = {
          ...constraints,
          audio: {
            ...audio,
            echoCancellation: false,
            noiseSuppression: false,
            autoGainControl: false,
          },
        };
      }
      return original(constraints);
    };
  });
  await page.goto("/", { waitUntil: "networkidle" });
  await waitForWebRTCReady(page);
  await page.getByTestId("action-bar-host-media").click();
  await expect(page.getByTestId("host-media-popover")).toBeVisible();
}

const sendStats = (page: Page) => page.evaluate(() => window.__kvmTestHooks!.getCameraSendStats());

// The browser sends frames only while the host reads the camera.
async function shareCamera(page: Page) {
  await page.getByTestId("host-media-camera-share").click();
  await expect(page.getByTestId("host-media-camera-stop")).toBeVisible();
}

function installBusyCamera() {
  const canvas = document.createElement("canvas");
  canvas.width = 1280;
  canvas.height = 720;
  const stream = canvas.captureStream(30);
  const offscreen = canvas.transferControlToOffscreen();
  const source = `
    let ctx, noise, marker = 0, drawn = -1;
    const draw = () => {
      ctx.fillStyle = "#6a7a8a";
      ctx.fillRect(0, 0, 1280, 720);
      const ox = Math.floor(Math.random() * 512), oy = Math.floor(Math.random() * 512);
      for (let y = -oy; y < 720; y += 512) for (let x = -ox; x < 1280; x += 512) ctx.drawImage(noise, x, y);
      ctx.fillStyle = marker ? "#ff2020" : "#2020ff";
      ctx.fillRect(384, 216, 512, 288);
      if (marker !== drawn) {
        drawn = marker;
        postMessage({ marker, at: performance.timeOrigin + performance.now() });
      }
    };
    onmessage = e => {
      if (!e.data.canvas) { marker = e.data.marker; return; }
      ctx = e.data.canvas.getContext("2d");
      noise = new OffscreenCanvas(512, 512);
      const image = new ImageData(512, 512);
      for (let i = 0; i < image.data.length; i += 4) {
        const v = Math.random() * 255;
        image.data[i] = v; image.data[i + 1] = v; image.data[i + 2] = v; image.data[i + 3] = 26;
      }
      noise.getContext("2d").putImageData(image, 0, 0);
      setInterval(draw, 1000 / 30);
    };`;
  const worker = new Worker(URL.createObjectURL(new Blob([source], { type: "text/javascript" })));
  const flips: MarkerFlip[] = [];
  worker.onmessage = e => flips.push(e.data as MarkerFlip);
  worker.postMessage({ canvas: offscreen }, [offscreen]);
  Object.assign(window, {
    __cameraMarker: { flips, set: (marker: number) => worker.postMessage({ marker }) },
  });
  const original = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
  navigator.mediaDevices.getUserMedia = constraints =>
    constraints?.video ? Promise.resolve(stream) : original(constraints);
}

interface MarkerFlip {
  marker: number;
  at: number;
}

interface CameraMarker {
  flips: MarkerFlip[];
  set: (marker: number) => void;
}

async function moveMouseWhileCameraChanges(page: Page, clockOffset: number) {
  await agent!.clearMouseEvents();
  const { moves, flips } = await page.evaluate(async () => {
    const hooks = window.__kvmTestHooks!;
    const camera = (window as unknown as { __cameraMarker: CameraMarker }).__cameraMarker;
    const first = camera.flips.length;
    const moves: { x: number; at: number }[] = [];
    for (let i = 0; i < 300; i++) {
      if (i % 50 === 25) camera.set((i - 25) % 100 === 0 ? 1 : 0);
      const x = 1000 + i * 7;
      moves.push({ x, at: performance.timeOrigin + performance.now() });
      hooks.sendAbsMouseMove(x, 2000 + (i % 50) * 11, 0);
      await new Promise(resolve => setTimeout(resolve, 16));
    }
    await new Promise(resolve => setTimeout(resolve, 1000));
    return { moves, flips: camera.flips.slice(first) };
  });
  const arrivedAt = new Map<number, number>();
  for (const event of await agent!.getMouseEvents()) {
    if (event.type === "mouse_move_abs" && !arrivedAt.has(event.x)) {
      arrivedAt.set(event.x, event.time_ms - clockOffset);
    }
  }
  const mouseMs = moves.filter(m => arrivedAt.has(m.x)).map(m => arrivedAt.get(m.x)! - m.at);
  return { mouseMs, sent: moves.length, flips };
}

function percentile(values: number[], q: number) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.round(q * (sorted.length - 1))];
}

async function shareMicrophone(page: Page) {
  await page.getByTestId("host-media-microphone-share").click();
  await expect(page.getByTestId("host-media-microphone-stop")).toBeVisible();
}

const speakerPackets = (page: Page) =>
  page.evaluate(async () => {
    const stats = await window.__kvmTestHooks!._getPeerConnection!()!.getStats();
    let packets = 0;
    stats.forEach(report => {
      if (report.type === "inbound-rtp" && report.kind === "audio") {
        packets += report.packetsReceived as number;
      }
    });
    return packets;
  });

async function shownLevel(page: Page, source: "speaker" | "microphone") {
  const meter = page.getByTestId(`host-media-${source}-level`);
  return Number(await meter.getAttribute("aria-valuenow"));
}

function expectColor(
  c: CameraCaptureResult,
  expected: { r: number; g: number; b: number },
  actual = c.mean,
) {
  const detail = JSON.stringify(c);
  expect(Math.abs(actual.r - expected.r), detail).toBeLessThan(COLOR_TOLERANCE);
  expect(Math.abs(actual.g - expected.g), detail).toBeLessThan(COLOR_TOLERANCE);
  expect(Math.abs(actual.b - expected.b), detail).toBeLessThan(COLOR_TOLERANCE);
}

test.beforeAll(async ({ browser }) => {
  skipWithoutRemoteHost();
  await Promise.all([agent!.ensureDeployed(), ensureNoPasswordViaAPI()]);
  const page = await browser.newPage();
  try {
    await page.goto("/");
    await waitForWebRTCReady(page);
    originalHardware = await captureHardwareState(page);
    await configureTestUSB(page, originalHardware);
    await setDevices(page, { camera: true, microphone: true });
  } finally {
    await page.close();
  }
  await waitForCamera(true);
});

test.afterAll(async ({ browser }) => {
  fs.rmSync(mediaDir, { recursive: true, force: true });
  if (!originalHardware) return;
  const page = await browser.newPage();
  try {
    await restoreHardwareState(page, originalHardware);
  } finally {
    await page.close();
  }
});

test("the host camera shows the browser camera in every mode @camera", async ({ page }) => {
  test.setTimeout(90_000);
  await openSession(page);
  await shareCamera(page);

  const modes: CameraCaptureRequest[] = [
    { width: 640, height: 480, fps: 30, seconds: 4 },
    { width: 1280, height: 720, fps: 30, seconds: 4 },
    { width: 640, height: 360, fps: 30, seconds: 4 },
  ];
  for (const mode of modes) {
    const before = await cameraState(page);
    const c = await agent!.captureCamera(mode);
    const detail = `${mode.width}x${mode.height}@${mode.fps}: ${JSON.stringify(c)}`;
    expect(c.invalid, detail).toBe(0);
    expect(c.wrong_size, detail).toBe(0);
    expect(c.fps, detail).toBeGreaterThan(mode.fps * 0.8);
    expect(c.max_gap_ms, detail).toBeLessThan(400);
    expectColor(c, GREEN);
    // The browser sends a frame or two of the size before while it changes.
    const after = await cameraState(page);
    expect(after.rejected - before.rejected, `${detail} ${JSON.stringify(after)}`).toBeLessThan(5);
  }
});

test("the mouse stays quick while the camera sends a busy picture @camera", async ({ page }) => {
  test.setTimeout(90_000);
  await page.addInitScript(installBusyCamera);
  await openSession(page);
  const clockOffset = await agent!.clockOffsetMs();

  const capture = agent!.captureCamera({
    width: 1280,
    height: 720,
    fps: 30,
    seconds: 16,
    timeline: true,
  });
  await shareCamera(page);
  await expect.poll(async () => (await sendStats(page))?.frames ?? 0).toBeGreaterThan(40);

  const { mouseMs, sent, flips } = await moveMouseWhileCameraChanges(page, clockOffset);
  const stats = await sendStats(page);
  const mouse = `mouse p50 ${percentile(mouseMs, 0.5)} ms, p95 ${percentile(mouseMs, 0.95)} ms of ${sent}`;
  console.log(`camera: ${mouse}; ${JSON.stringify(stats)}`);
  expect(mouseMs.length, mouse).toBeGreaterThan(sent * 0.98);
  expect(percentile(mouseMs, 0.5), mouse).toBeLessThan(20);
  expect(percentile(mouseMs, 0.95), mouse).toBeLessThan(60);

  const timeline = ((await capture).timeline ?? []).map(sample => ({
    at: sample.time_ms - clockOffset,
    marker: sample.center.r > sample.center.b ? 1 : 0,
  }));
  const cameraMs = flips.flatMap(flip => {
    const shown = timeline.find(s => s.at >= flip.at && s.marker === flip.marker);
    return shown ? [shown.at - flip.at] : [];
  });
  const camera = `camera delays ${cameraMs.map(Math.round).join(", ")} ms of ${flips.length} changes; ${JSON.stringify(stats)}`;
  expect(flips.length, camera).toBe(6);
  expect(cameraMs.length, camera).toBe(flips.length);
  expect(percentile(cameraMs, 0.5), camera).toBeLessThan(300);
  expect(stats!.fps, camera).toBeGreaterThan(8);
});

test("the mouse stays quick with speaker, microphone and camera together @camera @microphone", async ({
  page,
}) => {
  test.setTimeout(150_000);
  await page.addInitScript(installBusyCamera);
  await openSession(page);
  const usb = (await callJsonRpc(page, "getUsbDevices")) as Record<string, boolean>;
  try {
    await setDevices(page, { audio: true });
    await callJsonRpc(page, "setAudioConfig", { params: { enabled: true } });
    await waitForCamera(true);
    await openSession(page);
    await waitForAudioStream(page);
    await expect.poll(() => shownLevel(page, "speaker")).toBeLessThan(-50);
    await agent!.startAudioTone();
    await expect.poll(() => shownLevel(page, "speaker")).toBeGreaterThan(-30);
    const clockOffset = await agent!.clockOffsetMs();
    await shareMicrophone(page);
    const capture = agent!.captureCamera({ width: 1280, height: 720, fps: 30, seconds: 16 });
    const recording = agent!.recordMicrophone({ seconds: 14, tone_hz: TONE_HZ });
    await shareCamera(page);
    await expect.poll(async () => (await sendStats(page))?.frames ?? 0).toBeGreaterThan(40);

    const microphoneBefore = await microphoneState(page);
    const speakerBefore = await speakerPackets(page);
    const startedAt = Date.now();
    const { mouseMs, sent } = await moveMouseWhileCameraChanges(page, clockOffset);
    const seconds = (Date.now() - startedAt) / 1000;
    const speakerRate = ((await speakerPackets(page)) - speakerBefore) / seconds;
    const microphoneAfter = await microphoneState(page);
    const stats = await sendStats(page);

    const detail = `mouse p50 ${percentile(mouseMs, 0.5)} ms, p95 ${percentile(mouseMs, 0.95)} ms of ${sent}; speaker ${speakerRate.toFixed(1)} packets/s; ${JSON.stringify(stats)}; ${JSON.stringify(microphoneAfter)}`;
    console.log(`speaker, microphone and camera: ${detail}`);
    expect(mouseMs.length, detail).toBeGreaterThan(sent * 0.98);
    expect(percentile(mouseMs, 0.5), detail).toBeLessThan(25);
    expect(percentile(mouseMs, 0.95), detail).toBeLessThan(80);
    expect(stats!.fps, detail).toBeGreaterThan(8);
    const captured = await capture;
    expect(captured.fps, JSON.stringify(captured)).toBeGreaterThan(8);
    expect(captured.invalid, JSON.stringify(captured)).toBe(0);
    expect(speakerRate, detail).toBeGreaterThan(45);
    expect(microphoneAfter.packets - microphoneBefore.packets, detail).toBeGreaterThan(
      seconds * 45,
    );
    expect(microphoneAfter.underruns - microphoneBefore.underruns, detail).toBeLessThanOrEqual(1);
    const recorded = await recording;
    expect(recorded.tone_ratio, JSON.stringify(recorded)).toBeGreaterThan(0.85);
  } finally {
    await agent!.stopAudioTone().catch(() => undefined);
    await callJsonRpc(page, "setAudioConfig", { params: { enabled: false } });
    await setDevices(page, { audio: usb.audio });
    await waitForCamera(true);
  }
});

test("the speaker switch starts and stops the sound in one session @speaker", async ({ page }) => {
  test.setTimeout(120_000);
  await openSession(page);
  const usb = (await callJsonRpc(page, "getUsbDevices")) as Record<string, boolean>;
  const sound = await callJsonRpc(page, "getAudioConfig");
  try {
    await setDevices(page, { audio: true });
    await callJsonRpc(page, "setAudioConfig", { params: { enabled: false } });
    await waitForCamera(true);
    await openSession(page);
    let loads = 0;
    page.on("load", () => loads++);
    const status = page.getByTestId("host-media-speaker-status");

    await page.getByTestId("host-media-speaker-turn-on").click();
    await expect(status).toHaveText("On");
    await agent!.startAudioTone();
    await expect.poll(() => shownLevel(page, "speaker")).toBeGreaterThan(-30);

    await page.getByTestId("host-media-speaker-turn-off").click();
    await expect(status).toHaveText("Off");
    await page.waitForTimeout(1000);
    const silent = await speakerPackets(page);
    await page.waitForTimeout(2000);
    expect(await speakerPackets(page)).toBe(silent);

    await page.getByTestId("host-media-speaker-turn-on").click();
    await expect(status).toHaveText("On");
    await expect.poll(() => speakerPackets(page)).toBeGreaterThan(silent + 50);
    await expect.poll(() => shownLevel(page, "speaker")).toBeGreaterThan(-30);
    expect(loads).toBe(0);
  } finally {
    await agent!.stopAudioTone().catch(() => undefined);
    await callJsonRpc(page, "setAudioConfig", { params: sound });
    await setDevices(page, { audio: usb.audio });
    await waitForCamera(true);
  }
});

test("the camera row shows the start until the browser opens the camera @camera", async ({
  page,
}) => {
  await openSession(page);
  await page.evaluate(() => {
    const original = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
    navigator.mediaDevices.getUserMedia = async constraints => {
      await new Promise<void>(open => window.addEventListener("open-camera", () => open()));
      return original(constraints);
    };
  });

  await page.getByTestId("host-media-camera-share").click();
  await expect(page.getByTestId("host-media-camera-status")).toHaveText("Starting");
  await expect(page.getByTestId("host-media-camera-share")).toBeDisabled();

  await page.evaluate(() => window.dispatchEvent(new Event("open-camera")));
  await expect(page.getByTestId("host-media-camera-stop")).toBeVisible();
  await expect(page.getByTestId("host-media-camera-status")).not.toHaveText("Starting");
});

test("the host camera shows black when the browser does not share @camera", async ({ page }) => {
  test.setTimeout(60_000);
  await openSession(page);

  const idle = await agent!.captureCamera({ width: 1280, height: 720, fps: 30, seconds: 2.5 });
  expect(idle.frames, JSON.stringify(idle)).toBeGreaterThan(0);
  expect(idle.invalid, JSON.stringify(idle)).toBe(0);
  expectColor(idle, { r: 0, g: 0, b: 0 });

  await shareCamera(page);
  const open = agent!.captureCamera({
    width: 1280,
    height: 720,
    fps: 30,
    seconds: 6,
    timeline: true,
  });
  await page.waitForTimeout(2_500);
  await page.getByTestId("host-media-camera-stop").click();
  await expect(page.getByTestId("host-media-camera-share")).toBeVisible();
  const stopped = await open;
  const samples = stopped.timeline ?? [];
  expect(stopped.invalid, JSON.stringify(stopped)).toBe(0);
  expect(
    samples.some(s => s.center.g > 128),
    JSON.stringify(stopped),
  ).toBe(true);
  expectColor(stopped, { r: 0, g: 0, b: 0 }, samples.at(-1)!.center);
});

test("the host records the browser microphone @microphone", async ({ page }) => {
  test.setTimeout(60_000);
  await openSession(page);
  await shareMicrophone(page);
  await expect.poll(() => shownLevel(page, "microphone")).toBeGreaterThan(TONE_DB - 3);
  expect(await shownLevel(page, "microphone")).toBeLessThan(TONE_DB + 3);

  const rec = await agent!.recordMicrophone({ seconds: 3, tone_hz: TONE_HZ });
  const detail = JSON.stringify(rec);
  expect(rec.peak, detail).toBeGreaterThan(4000);
  expect(rec.tone_ratio, detail).toBeGreaterThan(0.85);
  expect(rec.silent_gaps, detail).toBeLessThanOrEqual(10);

  // The counts start with the first recording: the Mini takes packets only
  // while the host records.
  const before = await microphoneState(page);
  const steady = await agent!.recordMicrophone({ seconds: 5, tone_hz: TONE_HZ });
  const after = await microphoneState(page);
  const counts = `${JSON.stringify(steady)} ${JSON.stringify(after)}`;
  console.log(`microphone: ${counts}`);
  expect(steady.silent_gaps, counts).toBe(0);
  expect(steady.tone_ratio, counts).toBeGreaterThan(0.95);
  expect(after.packets - before.packets, counts).toBeGreaterThan(5 * 45);
  expect(after.underruns - before.underruns, counts).toBeLessThanOrEqual(1);
  expect(after.decodeErrors - before.decodeErrors, counts).toBe(0);

  await page.getByTestId("host-media-microphone-stop").click();
  await expect(page.getByTestId("host-media-microphone-share")).toBeVisible();
  await expect(page.getByTestId("host-media-microphone-level")).toHaveCount(0);
  const stopped = await agent!.recordMicrophone({ seconds: 1.5, tone_hz: TONE_HZ });
  expect(stopped.peak, JSON.stringify(stopped)).toBeLessThan(100);
});

test("the camera comes back after other USB devices change @camera", async ({ page }) => {
  test.setTimeout(120_000);
  await openSession(page);

  for (const massStorage of [false, true]) {
    await setDevices(page, { mass_storage: massStorage });
    await waitForCamera(true, 30_000);
  }
  await openSession(page);
  await shareCamera(page);
  const c = await agent!.captureCamera({ width: 1280, height: 720, fps: 30, seconds: 3 });
  expect(c.invalid, JSON.stringify(c)).toBe(0);
  expect(c.fps, JSON.stringify(c)).toBeGreaterThan(8);
  expectColor(c, GREEN);
});

test("turning the camera off removes it from the host @camera", async ({ page }) => {
  test.setTimeout(90_000);
  await openSession(page);
  try {
    await setDevices(page, { camera: false });
    await waitForCamera(false, 30_000);
    await expect
      .poll(
        async () =>
          (await agent!.recordMicrophone({ seconds: 0.5, tone_hz: TONE_HZ }).catch(() => null))
            ?.samples ?? 0,
        { timeout: 20_000, intervals: [1_000] },
      )
      .toBeGreaterThan(0);
  } finally {
    await setDevices(page, { camera: true });
    await waitForCamera(true, 30_000);
  }
});
