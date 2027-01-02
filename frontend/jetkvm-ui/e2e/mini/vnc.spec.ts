import type { Page } from "@playwright/test";

import { connectViewer, VIEWERS } from "../../../../tools/integration/lib/vnc.mjs";
import type { VncState } from "../../src/hooks/stores";
import { callJsonRpc, waitForWebRTCReady, withRpcPage } from "../helpers";
import { test, expect } from "../helpers/test";

const PASSWORD = "e2evnc12";
const NEW_PASSWORD = "e2enew34";

// A viewer ends the browser session, which stops its video on purpose.
test.use({ videoWatch: false });

const vncState = async (page: Page) => (await callJsonRpc(page, "getVNCState")) as VncState;

const view = (password: string) =>
  connectViewer({
    host: new URL(process.env.JETKVM_URL!).hostname.replace(/^\[|\]$/g, ""),
    port: 5900,
    password,
    encodings: VIEWERS.jpeg,
  });

async function openSettings(page: Page) {
  await page.goto("/settings/vnc", { waitUntil: "networkidle" });
  await waitForWebRTCReady(page, 60_000);
  await expect(page.getByRole("switch", { name: "Enable VNC" })).toBeEnabled();
}

async function reset(page: Page) {
  await callJsonRpc(page, "setVNCEnabled", { enabled: false });
  await callJsonRpc(page, "setVNCPassword", { password: "" });
}

test.describe("VNC settings page (Mini)", () => {
  test.setTimeout(120_000);

  let changed = false;

  test.beforeAll(async ({ browser }) => {
    await withRpcPage(browser, async page => {
      test.skip(
        (await vncState(page)).vncPassword,
        "the Mini has a VNC password that this suite cannot put back; remove it first",
      );
      changed = true;
      await reset(page);
    });
  });

  test.afterAll(async ({ browser }) => {
    if (changed) await withRpcPage(browser, reset);
  });

  test("the switch asks for a password, and a viewer then takes over from the browser", async ({
    page,
  }) => {
    await openSettings(page);
    const toggle = page.getByRole("switch", { name: "Enable VNC" });
    await expect(callJsonRpc(page, "setVNCEnabled", { enabled: true })).rejects.toThrow(
      /password/i,
    );

    await toggle.click();
    await page.getByLabel(/VNC password/).fill(PASSWORD);
    await page.getByRole("button", { name: "Cancel", exact: true }).click();
    await expect(toggle).not.toBeChecked();
    expect(await vncState(page)).toMatchObject({ enabled: false, vncPassword: false });

    await toggle.click();
    await page.getByLabel(/VNC password/).fill(PASSWORD);
    await page.getByRole("button", { name: "Save", exact: true }).click();
    await expect.poll(async () => (await vncState(page)).enabled).toBe(true);
    await expect(toggle).toBeChecked();
    await expect(page.getByText(`${new URL(process.env.JETKVM_URL!).hostname}:5900`)).toBeVisible();

    const viewer = await view(PASSWORD);
    try {
      await expect.poll(() => viewer.stats().updates, { timeout: 20_000 }).toBeGreaterThan(0);
      await expect(page.getByRole("button", { name: "Use Here", exact: true })).toBeVisible();
      await page.getByRole("button", { name: "Use Here", exact: true }).click();
      await expect.poll(() => viewer.stats().connected, { timeout: 20_000 }).toBe(false);
    } finally {
      await viewer.close();
    }
    await waitForWebRTCReady(page, 60_000);
  });

  test("the password can be changed while VNC is off", async ({ page }) => {
    await withPassword(page);
    await page.getByTestId("vnc-change-password").click();
    await page.getByLabel(/VNC password/).fill(NEW_PASSWORD);
    await page.getByRole("button", { name: "Save", exact: true }).click();
    await expect(page.getByTestId("vnc-change-password")).toBeVisible();
    expect((await vncState(page)).enabled).toBe(false);

    await page.getByRole("switch", { name: "Enable VNC" }).click();
    await expect.poll(async () => (await vncState(page)).enabled).toBe(true);
    await expect(page.getByLabel(/VNC password/)).toBeHidden();
    await expect(view(PASSWORD)).rejects.toThrow(/Wrong password/);
    await (await view(NEW_PASSWORD)).close();
  });
});

async function withPassword(page: Page) {
  await openSettings(page);
  await callJsonRpc(page, "setVNCEnabled", { enabled: false });
  await callJsonRpc(page, "setVNCPassword", { password: PASSWORD });
  await openSettings(page);
}
