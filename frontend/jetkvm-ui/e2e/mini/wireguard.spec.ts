import type { Page } from "@playwright/test";

import {
  hasOwnConfig,
  NO_CONFIG,
  OWN_CONFIG,
  serverRefusal,
  startServer,
} from "../../../../tools/combined_load/runner/wireguard.mjs";
import { callJsonRpc, skipWithoutCapability, waitForWebRTCReady, withRpcPage } from "../helpers";
import { test, expect } from "../helpers/test";

interface Server {
  conf: string;
  address: string;
  devicePublicKey: string;
  secrets: string[];
  close(): Promise<void>;
}

async function openSettings(page: Page) {
  await page.goto("/settings/wireguard", { waitUntil: "networkidle" });
  await waitForWebRTCReady(page, 60_000);
}

async function removeConfig(page: Page) {
  await callJsonRpc(page, "setWireguardSettings", { settings: NO_CONFIG });
}

test.describe("WireGuard settings page (Mini)", () => {
  test.setTimeout(180_000);

  let server: Server | undefined;
  let changed = false;

  test.beforeAll(async ({ browser }) => {
    await withRpcPage(browser, async page => {
      await skipWithoutCapability(page, "wireguard");
      const { enabled } = (await callJsonRpc(page, "getTailscaleConfig")) as { enabled: boolean };
      test.skip(enabled, "Tailscale is on");
      test.skip(hasOwnConfig(await callJsonRpc(page, "getWireguardSettings")), OWN_CONFIG);
      changed = true;
      await removeConfig(page);
    });
  });

  test.afterAll(async ({ browser }) => {
    try {
      if (changed) await withRpcPage(browser, removeConfig);
    } finally {
      await server?.close();
    }
  });

  test("a config file connects the Mini, and the page it serves in the VPN works", async ({
    page,
    browser,
  }) => {
    const refusal = serverRefusal();
    test.skip(refusal !== null, refusal ?? "");
    server = (await startServer({ url: process.env.JETKVM_URL! })) as Server;
    const { conf, address, devicePublicKey, secrets } = server;
    await openSettings(page);

    await test.step("the file connects and shows what the server needs", async () => {
      await page.getByTestId("wireguard-file").setInputFiles({
        name: "mini.conf",
        mimeType: "text/plain",
        buffer: Buffer.from(conf),
      });
      await expect(page.getByTestId("wireguard-peer-status")).toHaveText("Connected", {
        timeout: 30_000,
      });
      await expect(page.getByText(address, { exact: true })).toBeVisible();
      await expect(page.getByText(devicePublicKey, { exact: true })).toBeVisible();
      const html = await page.content();
      for (const secret of secrets)
        expect(html.includes(secret), "a key is on the page").toBe(false);
    });

    await test.step("the page opens at the address in the VPN", async () => {
      const context = await browser.newContext({ ignoreHTTPSErrors: true });
      try {
        const vpnPage = await context.newPage();
        const { protocol } = new URL(process.env.JETKVM_URL!);
        await vpnPage.goto(`${protocol}//${address}/settings/wireguard`);
        await waitForWebRTCReady(vpnPage, 60_000);
        await expect(vpnPage.getByTestId("wireguard-peer-status")).toHaveText("Connected");
      } finally {
        await context.close();
      }
    });

    await test.step("the switch turns it off and on with the stored keys", async () => {
      await openSettings(page);
      const enabled = page.getByTestId("wireguard-enabled");
      await enabled.click();
      await expect(enabled).not.toBeChecked();
      await expect(page.getByTestId("wireguard-peer-status")).toHaveCount(0);
      await enabled.click();
      await expect(enabled).toBeChecked();
      await expect(page.getByTestId("wireguard-peer-status")).toHaveText("Connected", {
        timeout: 30_000,
      });
    });

    await test.step("removing it leaves no config on the Mini", async () => {
      await page.getByTestId("wireguard-remove").click();
      await page.getByRole("dialog").getByRole("button", { name: "Remove" }).click();
      await expect(page.getByTestId("wireguard-add-file")).toBeVisible();
      const stored = (await callJsonRpc(page, "getWireguardSettings")) as typeof NO_CONFIG;
      expect(stored).toMatchObject(NO_CONFIG);
    });
  });

  test("text that is not a config shows why, stays in the field and stores nothing", async ({
    page,
  }) => {
    await openSettings(page);
    await page.getByTestId("wireguard-paste").click();
    const text = "[Interface]\nPrivateKey = not-a-key\nAddress = 10.8.0.5/24\n";
    await page.getByTestId("wireguard-paste-text").fill(text);
    await page.getByTestId("wireguard-connect").click();
    await expect(page.getByTestId("wireguard-error")).toContainText(/key/i);
    await expect(page.getByTestId("wireguard-paste-text")).toHaveValue(text);
    expect(await callJsonRpc(page, "getWireguardSettings")).toMatchObject(NO_CONFIG);
  });
});
