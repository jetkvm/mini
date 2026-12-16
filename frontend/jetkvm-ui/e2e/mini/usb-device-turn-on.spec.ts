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

async function monitorCapture(page: Page) {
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
  return () =>
    page.evaluate(() =>
      (window as unknown as { __captured: MediaStreamTrack[] }).__captured.map(t => t.readyState),
    );
}

const usbPreset = (page: Page) => page.getByTestId("usb-device-preset");
async function choosePreset(page: Page, name: string) {
  await usbPreset(page).click();
  await page.getByRole("option", { name, exact: true }).click();
}

test("the popover enables each USB input without sharing or changing other devices", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const captured = await monitorCapture(page);
  const set = { ...FULL, mass_storage: false, camera: false, microphone: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    const button = page.getByTestId("action-bar-host-media");
    await expect(button).toHaveAccessibleName(/Audio & camera/i);
    await button.click();
    await expect(page.getByTestId("host-media-speaker")).toBeVisible();
    const microphone = page.getByTestId("host-media-microphone-turn-on");
    await expect(microphone).toBeVisible();
    await page.getByTestId("host-media-camera-turn-on").click();
    const camera = page.getByTestId("host-media-camera-share");
    await expect(camera).toBeVisible({ timeout: 30_000 });
    expect(await devices(page)).toEqual({ ...set, camera: true });
    expect(await captured()).toEqual([]);

    await open(page, "/");
    await button.click();
    await expect(camera).toBeVisible({ timeout: 30_000 });
    await microphone.click();
    await expect(page.getByTestId("host-media-microphone-share")).toBeVisible({ timeout: 30_000 });
    await expect(camera).toBeVisible();
    expect(await devices(page)).toEqual({ ...set, camera: true, microphone: true });
    expect(await captured()).toEqual([]);
  });
});

test("the USB settings turn the camera on in the largest set", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, camera: false };
  await withDevices(page, set, async () => {
    await open(page, "/settings/usb");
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
  const captured = await monitorCapture(page);
  const set = { ...FULL, camera: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await page.getByTestId("host-media-microphone-share").click();
    await expect(page.getByTestId("host-media-microphone-stop")).toBeVisible({ timeout: 30_000 });
    expect(await captured()).toEqual(["live"]);

    await page.getByRole("button", { name: "Settings" }).click();
    await page.getByRole("link", { name: "USB", exact: true }).click();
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
    await open(page, "/settings/usb");
    const update = page.getByTestId("usb-device-update");
    const preset = usbPreset(page);
    await expect(preset).toHaveText("JetKVM default", { timeout: 30_000 });
    for (const [testId, device] of [
      ["usb-device-absolute-mouse", "absolute_mouse"],
      ["usb-device-relative-mouse", "relative_mouse"],
    ]) {
      await choosePreset(page, "Custom");
      const mouse = page.getByTestId(testId);
      await mouse.uncheck();
      await update.click();
      await expect
        .poll(() => devices(page), { timeout: 30_000 })
        .toEqual({ ...FULL, [device]: false });

      await expect(mouse).toBeEnabled({ timeout: 30_000 });
      await expect(mouse).not.toBeChecked();
      await mouse.check();
      await update.click();
      await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual(FULL);
      await expect(preset).toHaveText("JetKVM default", { timeout: 30_000 });
    }
  });
});

const modeShown = (page: Page, mode: "absolute" | "relative") =>
  expect(page.getByTestId(`mouse-mode-${mode}`)).toBeChecked();

test("the mouse settings turn on the USB mouse of the chosen mode when it is off", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const set = { ...FULL, relative_mouse: false };
  await withDevices(page, set, async () => {
    await storeMouseMode(page, "relative");
    await open(page, "/settings/input");
    await modeShown(page, "absolute");

    await page.getByTestId("mouse-mode-relative").click();
    await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual(FULL);
    await modeShown(page, "relative");
  });
});

test("the default USB preset enables both mice, camera and microphone", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, absolute_mouse: false };
  await withDevices(page, set, async () => {
    await open(page, "/settings/usb");
    const preset = usbPreset(page);
    await expect(preset).toHaveText("Custom");

    await page.getByTestId("usb-device-restore-default").click();
    await expect.poll(() => devices(page), { timeout: 30_000 }).toEqual(FULL);
    await expect(preset).toHaveText("JetKVM default", { timeout: 30_000 });
    await choosePreset(page, "Without camera and microphone");
    await expect
      .poll(() => devices(page), { timeout: 30_000 })
      .toEqual({ ...FULL, camera: false, microphone: false });
  });
});
