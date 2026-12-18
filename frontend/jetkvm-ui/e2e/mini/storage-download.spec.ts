import { readFile } from "node:fs/promises";
import { randomBytes } from "node:crypto";
import { test, expect, videoStops } from "../helpers/test";
import {
  callJsonRpc,
  ensureNoPasswordViaAPI,
  ensureRpcReady,
  skipWithoutCapability,
} from "../helpers";

test("download an image from the TF card with its original name and bytes", async ({ page }) => {
  videoStops("the media dialog pauses video");
  await ensureNoPasswordViaAPI();
  await ensureRpcReady(page, { navigateFirst: true });
  await skipWithoutCapability(page, "removable_storage");
  await callJsonRpc(page, "unmountImage").catch(() => undefined);
  const filename = `UEFI + logs ${Date.now()}%.img`;
  const data = randomBytes(65536 + 512);
  const start = (await callJsonRpc(page, "startStorageFileUpload", {
    filename,
    size: data.length,
  })) as { dataChannel: string };
  try {
    const upload = await page.request.post(
      `/storage/upload?uploadId=${encodeURIComponent(start.dataChannel)}`,
      { data },
    );
    expect(upload.status()).toBe(200);
    await page.getByRole("button", { name: "Virtual media" }).click();
    const media = page.getByRole("dialog", { name: "Virtual media" });
    const row = media.getByRole("listitem").filter({ hasText: filename });
    const more = row.getByRole("button", { name: "More" });
    await more.click();
    const [download] = await Promise.all([
      page.waitForEvent("download"),
      page.getByRole("menuitem", { name: "Download" }).click(),
    ]);
    expect(download.suggestedFilename()).toBe(filename);
    expect(await readFile(await download.path())).toEqual(data);
    await more.click();
    await page.getByRole("menuitem", { name: "Delete" }).click();
    await row.getByRole("button", { name: "Delete" }).click();
    await expect(row).toHaveCount(0);
  } finally {
    await callJsonRpc(page, "deleteStorageFile", { filename }).catch(() => undefined);
  }
});
