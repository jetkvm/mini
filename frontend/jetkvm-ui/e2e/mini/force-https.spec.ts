import { callJsonRpc, openAccessSettings, waitForWebRTCReady } from "../helpers";
import { test, expect } from "../helpers/test";

test("Force HTTPS can be toggled without replacing the TLS configuration", async ({ page }) => {
  await openAccessSettings(page);
  await waitForWebRTCReady(page, 60_000);
  const initial = (await callJsonRpc(page, "getTLSState")) as {
    mode: string;
    certificate: string;
    forceHttps?: boolean;
  };
  test.skip(typeof initial.forceHttps !== "boolean", "Force HTTPS is not supported");
  test.skip(
    initial.mode !== "disabled" && page.url().startsWith("http:"),
    "Use HTTPS on a TLS-enabled bench",
  );
  const checkbox = page.getByRole("checkbox", { name: "Force HTTPS" });
  const item = page.locator("label", { hasText: "Force HTTPS" });
  if (initial.mode === "disabled") {
    await expect(checkbox).toBeHidden();
    return;
  }
  try {
    await expect(checkbox).toBeVisible();
    if (await checkbox.isChecked()) await checkbox.click();
    await expect(checkbox).not.toBeChecked();
    await expect(checkbox).toBeEnabled();
    await item.screenshot({ path: test.info().outputPath("force-https-off.png") });
    await checkbox.click();
    await expect(checkbox).toBeChecked();
    await expect(checkbox).toBeEnabled();
    await item.screenshot({ path: test.info().outputPath("force-https-on.png") });
    expect(await callJsonRpc(page, "getTLSState")).toMatchObject({
      mode: initial.mode,
      certificate: initial.certificate,
      forceHttps: true,
    });
  } finally {
    await callJsonRpc(page, "setTLSState", { state: { forceHttps: initial.forceHttps } });
  }
});
