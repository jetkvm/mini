import { test, expect } from "../helpers/test";
import { callJsonRpc, skipWithoutRpc, waitForWebRTCReady } from "../helpers";

// Access point mode of a Wi-Fi Mini: the Network settings page shows how to
// reach the device through its own network, and asks before it turns the
// mode on. This spec never turns the mode on: that takes the Mini off the
// network that the test reaches it through.

interface AccessPoint {
  available: boolean;
  enabled: boolean;
  ssid: string;
  password: string;
}

async function accessPoint(page: Parameters<typeof callJsonRpc>[0]): Promise<AccessPoint> {
  return (await callJsonRpc(page, "getWifiAccessPoint")) as AccessPoint;
}

test("the Network settings page shows the access point and asks before it turns the mode on", async ({
  page,
}) => {
  await page.goto("/settings/network", { waitUntil: "networkidle" });
  // Not ensureRpcReady: its retries reload "/" and would leave this settings route.
  await waitForWebRTCReady(page, 60_000);
  await skipWithoutRpc(page, "getWifiAccessPoint", "access point mode");
  const device = await accessPoint(page);
  test.skip(!device.available, "the board has no Wi-Fi");

  // The name carries three bytes of the MAC; the password has three groups
  // of the characters that a reader of the display cannot mix up and that
  // fit its line.
  expect(device.ssid).toMatch(/^JetKVM_[0-9A-F]{6}$/);
  expect(device.password).toMatch(
    /^[a-hjknp-vx-z2-9]{4}-[a-hjknp-vx-z2-9]{4}-[a-hjknp-vx-z2-9]{4}$/,
  );
  expect(device.enabled, "the mode is off on a Mini that the test reaches").toBe(false);

  const card = page.getByTestId("wifi-access-point-settings");
  await expect(card).toBeVisible();
  await expect(card).toContainText(device.ssid);
  await expect(card).toContainText(device.password);
  await expect(card).toContainText("http://192.168.4.1");
  await expect(card.getByTestId("wifi-access-point-status")).toHaveText("Off");

  // The dialog tells the user what to join and where to go, because the
  // page cannot say it after the device has left the network.
  await card.getByRole("button", { name: "Turn on" }).click();
  const dialog = page.getByRole("dialog");
  await expect(dialog).toContainText(device.ssid);
  await expect(dialog).toContainText(device.password);
  await expect(dialog).toContainText("http://192.168.4.1");
  await expect(dialog).toContainText("5 minutes");

  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(dialog).toBeHidden();
  expect((await accessPoint(page)).enabled, "Cancel leaves the mode off").toBe(false);
  await expect(card.getByRole("button", { name: "Turn on" })).toBeVisible();
});
