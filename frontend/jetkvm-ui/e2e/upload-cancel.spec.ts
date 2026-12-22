import { mkdtempSync, truncateSync, writeFileSync } from "fs";
import { tmpdir } from "os";
import { join } from "path";

import type { Locator, Page } from "@playwright/test";

import { callJsonRpc, ensureNoPasswordViaAPI, ensureRpcReady } from "./helpers";
import { test, expect, videoStops } from "./helpers/test";

// Cancel Upload has to stop the request that is streaming the file, not just
// reset the view. What the device keeps of a stopped upload, and how the
// upload resumes, is tested without the page
// (tools/integration/tests/upload_cut_off.test.mjs).

const FILE_NAME = "e2e-upload-cancel.img";
// Large enough that the upload still runs when Cancel Upload is clicked.
const FILE_SIZE = 256 * 1024 * 1024;

// The device deletes nothing while the writer of a stopped upload is still
// at work, so the delete is asked for until the files are gone.
async function deleteImage(page: Page, name: string): Promise<void> {
  const names = [name, `${name}.incomplete`];
  await expect(async () => {
    const { files } = (await callJsonRpc(page, "listStorageFiles")) as {
      files: { filename: string }[];
    };
    const left = files.map(file => file.filename).filter(filename => names.includes(filename));
    for (const filename of left) await callJsonRpc(page, "deleteStorageFile", { filename });
    expect(left).toEqual([]);
  }).toPass({ timeout: 30_000 });
}

async function openVirtualMedia(page: Page): Promise<Locator> {
  await page.goto("/", { waitUntil: "networkidle" });
  await ensureRpcReady(page);
  await callJsonRpc(page, "unmountImage").catch(() => undefined);
  await page.getByRole("button", { name: "Virtual media" }).click();
  const media = page.getByRole("dialog", { name: "Virtual media" });
  await expect(media).toBeVisible();
  return media;
}

test.describe("Upload cancel", () => {
  let localPath = "";

  test.beforeAll(async ({ browser }) => {
    await ensureNoPasswordViaAPI();
    // A file without data blocks: it takes no space on this machine.
    localPath = join(mkdtempSync(join(tmpdir(), "jetkvm-e2e-")), FILE_NAME);
    writeFileSync(localPath, "");
    truncateSync(localPath, FILE_SIZE);
    const page = await browser.newPage();
    await ensureRpcReady(page, { navigateFirst: true });
    await deleteImage(page, FILE_NAME);
    await page.close();
  });

  test.afterAll(async ({ browser }) => {
    const page = await browser.newPage();
    await ensureRpcReady(page, { navigateFirst: true });
    await deleteImage(page, FILE_NAME);
    await page.close();
  });

  test("Cancel Upload stops the upload from the page", async ({ page }) => {
    test.setTimeout(90_000);

    const media = await openVirtualMedia(page);
    const capabilities = (await callJsonRpc(page, "getDeviceCapabilities")) as string[];
    if (capabilities.includes("wifi"))
      videoStops("the Wi-Fi Mini holds video off during an upload");

    await media.locator('input[type="file"]').setInputFiles(localPath);
    // The upload runs: the page shows that bytes have left the browser.
    const progress = media.getByRole("progressbar", { name: "Uploading…" });
    await expect
      .poll(async () => Number(await progress.getAttribute("aria-valuenow")), { timeout: 20_000 })
      .toBeGreaterThan(0);
    await expect(media.getByTestId("upload-time-left")).toHaveText(
      /^(\d+ s|About \d+ min|About \d+ h \d+ min) left$/,
      { timeout: 15_000 },
    );

    await page.setViewportSize({ width: 390, height: 844 });
    await expect(page.getByRole("button", { name: "Virtual media" })).toBeHidden();
    await expect(progress).toBeVisible();

    const [request] = await Promise.all([
      page.waitForEvent("requestfailed", {
        predicate: failed => failed.url().includes("/storage/upload"),
        timeout: 20_000,
      }),
      media.getByRole("button", { name: "Cancel", exact: true }).click(),
    ]);
    expect(request.failure()?.errorText, "the page ends the request of the upload").toBe(
      "net::ERR_ABORTED",
    );

    await expect(progress).toBeHidden();
    await expect(media.getByRole("button", { name: "Upload", exact: true })).toBeEnabled();
    const partial = media.getByRole("listitem").filter({ hasText: `${FILE_NAME}.incomplete` });
    await expect(partial.getByRole("button", { name: "Resume", exact: true })).toBeEnabled();
  });
});
