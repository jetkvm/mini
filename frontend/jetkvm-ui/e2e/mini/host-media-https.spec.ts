import type { Page } from "@playwright/test";

import { test, expect } from "../helpers/test";
import { callJsonRpc, ensureLocalAuthMode, getDeviceHost, waitForWebRTCReady } from "../helpers";

type Devices = Record<string, boolean>;

const httpUrl = `http://${getDeviceHost()}/`;
const httpsUrl = `https://${getDeviceHost()}/`;
const tlsMode = (mode: string) => ({ state: { mode, certificate: "", privateKey: "" } });
const CUSTOM_TLS = "the Mini does not give out the key of a custom certificate to put back";

test.use({ ignoreHTTPSErrors: true });

test.describe.configure({ mode: "serial" });

let original: { devices: Devices; tls: string } | undefined;

async function open(page: Page, url: string) {
  await page.goto(url);
  await page.waitForLoadState("networkidle");
  await waitForWebRTCReady(page);
}

async function openPopover(page: Page) {
  await page.getByTestId("action-bar-host-media").click();
  await expect(page.getByTestId("host-media-popover")).toBeVisible();
}

async function tls(page: Page) {
  return ((await callJsonRpc(page, "getTLSState")) as { mode: string }).mode;
}

async function httpsAnswers(page: Page) {
  try {
    return (await page.request.get(httpsUrl)).ok();
  } catch {
    return false;
  }
}

test.beforeAll(async ({ browser }) => {
  const page = await browser.newPage();
  try {
    await open(page, httpUrl);
    await ensureLocalAuthMode(page, { mode: "noPassword" });
    await waitForWebRTCReady(page);
    const devices = (await callJsonRpc(page, "getUsbDevices")) as Devices;
    original = { devices, tls: await tls(page) };
    if (original.tls === "custom") return;
    await callJsonRpc(
      page,
      "setUsbDevices",
      { devices: { ...devices, camera: false, microphone: true } },
      30_000,
    );
    if (original.tls !== "disabled") {
      await callJsonRpc(page, "setTLSState", tlsMode("disabled"), 30_000);
    }
  } finally {
    await page.close();
  }
});

test.afterAll(async ({ browser }) => {
  if (!original || original.tls === "custom") return;
  const page = await browser.newPage();
  try {
    await open(page, httpUrl);
    await callJsonRpc(page, "setTLSState", tlsMode(original.tls), 30_000);
    await callJsonRpc(page, "setUsbDevices", { devices: original.devices }, 30_000);
  } finally {
    await page.close();
  }
});

test("a plain HTTP page switches to HTTPS to share the microphone", async ({ page }) => {
  test.skip(original?.tls === "custom", CUSTOM_TLS);
  test.setTimeout(90_000);
  await open(page, httpUrl);
  await openPopover(page);
  await expect(page.getByTestId("host-media-https")).toBeVisible({ timeout: 30_000 });
  await expect(page.getByTestId("host-media-microphone-share")).toHaveCount(0);

  await page.getByTestId("host-media-https-switch").click();
  await page.waitForURL(url => url.protocol === "https:", { timeout: 30_000 });
  await page.waitForLoadState("networkidle");
  await waitForWebRTCReady(page);
  expect(await tls(page)).toBe("self-signed");
  await openPopover(page);
  await expect(page.getByTestId("host-media-microphone-share")).toBeVisible({ timeout: 30_000 });
  await expect(page.getByTestId("host-media-https")).toHaveCount(0);
});

test("a microphone permission the browser blocks shows on the microphone row", async ({ page }) => {
  test.skip(original?.tls === "custom", CUSTOM_TLS);
  test.setTimeout(90_000);
  await page.addInitScript(() => {
    if (!navigator.mediaDevices) return;
    navigator.mediaDevices.getUserMedia = () =>
      Promise.reject(new DOMException("Permission denied", "NotAllowedError"));
  });
  await open(page, httpUrl);
  if ((await tls(page)) === "disabled") {
    await callJsonRpc(page, "setTLSState", tlsMode("self-signed"), 30_000);
    await expect.poll(() => httpsAnswers(page), { timeout: 20_000 }).toBe(true);
  }
  await open(page, httpsUrl);
  await openPopover(page);

  const share = page.getByTestId("host-media-microphone-share");
  await expect(share).toBeEnabled({ timeout: 30_000 });
  await share.click();
  await expect(page.getByTestId("host-media-microphone-status")).toHaveText(
    "Blocked by the browser",
  );
  await expect(share).toBeEnabled();
});
