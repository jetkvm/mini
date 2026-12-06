import type { Page } from "@playwright/test";

import { test, expect } from "../helpers/test";
import { callJsonRpc, ensureLocalAuthMode, waitForWebRTCReady } from "../helpers";

type Devices = Record<string, boolean>;

const origin = process.env.JETKVM_URL ? new URL(process.env.JETKVM_URL).origin : "";

const FULL: Devices = {
  keyboard: true,
  absolute_mouse: true,
  relative_mouse: false,
  mass_storage: true,
  serial_console: false,
  audio: true,
  camera: true,
  microphone: true,
};

test.use({
  channel: "chromium",
  launchOptions: { args: [`--unsafely-treat-insecure-origin-as-secure=${origin}`] },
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

for (const mouse of ["absolute_mouse", "relative_mouse"]) {
  test(`the popover turns the USB camera on at once in the largest set with the ${mouse}`, async ({
    page,
  }) => {
    test.setTimeout(120_000);
    const set = {
      ...FULL,
      absolute_mouse: false,
      relative_mouse: false,
      [mouse]: true,
      camera: false,
    };
    await withDevices(page, set, async () => {
      await open(page, "/");
      await page.getByTestId("action-bar-host-media").click();
      await page.getByTestId("host-media-camera-turn-on").click();
      await expect(page.getByTestId("host-media-camera-share")).toBeVisible({ timeout: 30_000 });
      expect(await devices(page)).toEqual({ ...set, camera: true });
    });
  });
}

test("the popover turns the USB microphone on", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, microphone: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await page.getByTestId("host-media-microphone-turn-on").click();
    await expect(page.getByTestId("host-media-microphone-share")).toBeVisible({ timeout: 30_000 });
    expect(await devices(page)).toEqual({ ...set, microphone: true });
  });
});

test("the speaker popover turns USB audio on", async ({ page }) => {
  test.setTimeout(120_000);
  const set = { ...FULL, audio: false };
  await withDevices(page, set, async () => {
    await open(page, "/");
    await page.getByTestId("action-bar-host-media").click();
    await page.getByTestId("host-media-speaker-turn-on").click();
    await expect(page.getByTestId("host-media-popover")).toHaveCount(0, { timeout: 30_000 });
    await page.waitForLoadState("networkidle");
    await waitForWebRTCReady(page);
    await page.getByTestId("action-bar-host-media").click();
    await expect(page.getByTestId("host-media-speaker-status")).toHaveText("On");
    expect(await devices(page)).toEqual({ ...set, audio: true });
  });
});

test("the USB settings turn the relative mouse on again after the mouse was off", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const set = { ...FULL, absolute_mouse: false, relative_mouse: true };
  await withDevices(page, set, async () => {
    await open(page, "/settings/hardware");
    const mouse = page.getByTestId("usb-device-mouse");
    const update = page.getByTestId("usb-device-update");
    await expect(async () => {
      await mouse.uncheck();
      await update.click();
      expect(await devices(page)).toEqual({ ...set, relative_mouse: false });
    }).toPass({ timeout: 30_000 });
    await expect(async () => {
      await mouse.check();
      await update.click();
      expect(await devices(page)).toEqual(set);
    }).toPass({ timeout: 30_000 });
  });
});

test("the USB settings keep the relative mouse when they restore the default devices", async ({
  page,
}) => {
  test.setTimeout(120_000);
  const set = { ...FULL, absolute_mouse: false, relative_mouse: true };
  await withDevices(page, set, async () => {
    await open(page, "/settings/hardware");
    await page.getByTestId("usb-device-restore-default").click();
    await expect
      .poll(() => devices(page), { timeout: 30_000 })
      .toMatchObject({ absolute_mouse: false, relative_mouse: true, camera: false });
  });
});
