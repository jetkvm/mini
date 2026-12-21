import { callJsonRpc, openAccessSettings, waitForWebRTCReady } from "../helpers";
import { test, expect } from "../helpers/test";

test("a local network session sees the switch on and disabled, with the reason, and the Mini refuses to turn it off", async ({
  page,
}) => {
  await openAccessSettings(page);
  await waitForWebRTCReady(page, 60_000);
  expect(await callJsonRpc(page, "getLocalAccess")).toEqual({
    enabled: true,
    remoteSession: false,
  });
  const item = page.locator("label", { hasText: "Local network access" });
  const checkbox = item.locator('input[type="checkbox"]');
  await expect(checkbox).toBeChecked();
  await expect(checkbox).toBeDisabled();
  await expect(
    item.getByText("Open this page through Tailscale, WireGuard or JetKVM Cloud to turn it off."),
  ).toBeVisible();
  await item.screenshot({ path: test.info().outputPath("local-access-local-session.png") });
  await expect(callJsonRpc(page, "setLocalAccess", { enabled: false })).rejects.toThrow(
    /Open the web interface through Tailscale, WireGuard or JetKVM Cloud to turn this off/,
  );
  expect(await callJsonRpc(page, "getLocalAccess")).toEqual({
    enabled: true,
    remoteSession: false,
  });
});
