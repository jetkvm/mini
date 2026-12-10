import type { Page } from "@playwright/test";

import { test, expect } from "../helpers/test";
import { callJsonRpc, ensureLocalAuthMode, storeMouseMode, waitForWebRTCReady } from "../helpers";

type Devices = Record<string, boolean>;

const origin = process.env.JETKVM_URL ? new URL(process.env.JETKVM_URL).origin : "";

const FULL: Devices = {
  keyboard: true,
  absolute_mouse: true,
  relative_mouse: true,
  mass_storage: true,
  serial_console: false,
  audio: true,
  camera: true,
  microphone: true,
};

test.use({
  channel: "chromium",
  launchOptions: {
    args: [
      `--unsafely-treat-insecure-origin-as-secure=${origin}`,
      "--use-fake-ui-for-media-stream",
      "--use-fake-device-for-media-stream",
    ],
  },
});

test.describe.configure({ mode: "serial" });

async function open(page: Page, path: string) {
  await page.goto(path);
  await page.waitForLoadState("networkidle");
  await waitForWebRTCReady(page);
}

async function devices(page: Page) {
  return (await callJsonRpc(page, "getUsbDevices")) as Devices;
}

async function withDevices(page: Page, set: Devices, run: () => Promise<void>) {
  await open(page, "/");
  await ensureLocalAuthMode(page, { mode: "noPassword" });
  await waitForWebRTCReady(page);
  const original = await devices(page);
  const audio = (await callJsonRpc(page, "getAudioConfig")) as { enabled: boolean };
  try {
    await callJsonRpc(page, "setUsbDevices", { devices: set }, 30_000);
    await run();
  } finally {
    await callJsonRpc(page, "setUsbDevices", { devices: original }, 30_000);
    await callJsonRpc(page, "setAudioConfig", { params: audio }, 30_000);
  }
}

test("the popover has a microphone and a camera row only while their USB devices are on", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const set = { ...FULL, mass_storage: false, camera: false, microphone: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    const button = page.getByTestId("action-bar-host-media");
    await expect(button).toHaveText("Audio");
    await button.click();
    await expect(page.getByTestId("host-media-speaker")).toBeVisible();
    await expect(page.getByTestId("host-media-microphone")).toHaveCount(0);
    await expect(page.getByTestId("host-media-camera")).toHaveCount(0);

    await open(page, "/settings/hardware");
    await page.getByTestId("usb-device-camera").check();
    await page.getByTestId("usb-device-update").click();
    await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual({ ...set, camera: true });
    await expect(button).toHaveText("Audio & Camera");

    await open(page, "/");
    await expect(button).toHaveText("Audio & Camera");
    await button.click();
    await expect(page.getByTestId("host-media-camera-share")).toBeVisible({ timeout: 30_000 });
    await expect(page.getByTestId("host-media-microphone")).toHaveCount(0);
  });
});

test("the USB settings turn the camera on in the largest set", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, camera: false };
  await withDevices(page, set, async () => {
    await open(page, "/settings/hardware");
    await page.getByTestId("usb-device-camera").check();
    await page.getByTestId("usb-device-update").click();
    await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual(FULL);
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await expect(page.getByTestId("host-media-camera-share")).toBeVisible({ timeout: 30_000 });
  });
});

test("a microphone share stops when the USB microphone turns off", async ({ page }) => {
  test.setTimeout(120_000);
  await page.addInitScript(() => {
    const tracks: MediaStreamTrack[] = [];
    Object.assign(window, { __captured: tracks });
    const capture = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
    navigator.mediaDevices.getUserMedia = async constraints => {
      const media = await capture(constraints);
      tracks.push(...media.getTracks());
      return media;
    };
  });
  const captured = () =>
    page.evaluate(() =>
      (window as unknown as { __captured: MediaStreamTrack[] }).__captured.map(t => t.readyState),
    );
  const set = { ...FULL, camera: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await page.getByTestId("host-media-microphone-share").click();
    await expect(page.getByTestId("host-media-microphone-stop")).toBeVisible({ timeout: 30_000 });
    expect(await captured()).toEqual(["live"]);

    await page.getByRole("button", { name: "Settings" }).click();
    await page.getByRole("link", { name: "Hardware" }).click();
    await page.getByTestId("usb-device-microphone").uncheck();
    await page.getByTestId("usb-device-update").click();
    await expect
      .poll(() => devices(page), { timeout: 30_000 })
      .toEqual({ ...set, microphone: false });
    await expect.poll(captured).toEqual(["ended"]);
  });
});

test("the speaker popover turns USB audio on", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, audio: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await page.getByTestId("host-media-speaker-turn-on").click();
    await expect(page.getByTestId("host-media-speaker-status")).toHaveText("On", {
      timeout: 30_000,
    });
    expect(await devices(page)).toEqual({ ...set, audio: true });
  });
});

test("the USB settings turn each mouse off and on by itself", async ({ page }) => {
  test.setTimeout(180_000);
  await withDevices(page, FULL, async () => {
    await open(page, "/settings/hardware");
    const update = page.getByTestId("usb-device-update");
    for (const [testId, device] of [
      ["usb-device-absolute-mouse", "absolute_mouse"],
      ["usb-device-relative-mouse", "relative_mouse"],
    ]) {
      const mouse = page.getByTestId(testId);
      await expect(async () => {
        await mouse.uncheck();
        await update.click();
        expect(await devices(page)).toEqual({ ...FULL, [device]: false });
      }).toPass({ timeout: 30_000 });
      await expect(async () => {
        await mouse.check();
        await update.click();
        expect(await devices(page)).toEqual(FULL);
      }).toPass({ timeout: 30_000 });
    }
  });
});

const modeShown = (page: Page, mode: "absolute" | "relative") =>
  expect(page.getByTestId(`mouse-mode-${mode}`).locator("svg")).toHaveClass(/opacity-100/);

test("the mouse settings turn on the USB mouse of the chosen mode when it is off", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const set = { ...FULL, relative_mouse: false };
  await withDevices(page, set, async () => {
    await storeMouseMode(page, "relative");
    await open(page, "/settings/mouse");
    await modeShown(page, "absolute");

    await page.getByTestId("mouse-mode-relative").click();
    await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual(FULL);
    await modeShown(page, "relative");
  });
});

test("the USB settings match the default preset only with both mice", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, absolute_mouse: false, camera: false, microphone: false };
  await withDevices(page, set, async () => {
    await open(page, "/settings/hardware");
    const preset = page
      .locator("select")
      .filter({ has: page.locator('option[value="keyboard_only"]') });
    await expect(preset).toHaveValue("custom");

    await page.getByTestId("usb-device-restore-default").click();
    await expect
      .poll(() => devices(page), { timeout: 30_000 })
      .toEqual({ ...set, absolute_mouse: true });
    await expect(preset).toHaveValue("default", { timeout: 30_000 });
  });
});
