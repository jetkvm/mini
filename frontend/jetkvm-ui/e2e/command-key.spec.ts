import type { Page } from "@playwright/test";

import {
  ensureLocalAuthMode,
  getKeysDownState,
  waitForVideoDimensions,
  waitForWebRTCReady,
} from "./helpers";
import { test, expect } from "./helpers/test";

const SHIFT_LEFT = 0x02;
const META_LEFT = 0x08;

const heldModifiers = async (page: Page) => (await getKeysDownState(page))?.modifier;

test.beforeEach(async ({ page }) => {
  await page.addInitScript(() => {
    Object.defineProperty(navigator, "platform", { get: () => "MacIntel" });
  });
  await ensureLocalAuthMode(page, { mode: "noPassword" });
  await waitForWebRTCReady(page);
  await waitForVideoDimensions(page);
});

test("left Command stays held on macOS until it is released", async ({ page }) => {
  await page.keyboard.down("MetaLeft");
  await page.waitForTimeout(300);
  expect(await heldModifiers(page), "Command should still be held").toBe(META_LEFT);

  await page.keyboard.press("KeyC");
  await page.waitForTimeout(100);
  expect(await heldModifiers(page), "Command should outlast the shortcut").toBe(META_LEFT);

  await page.keyboard.up("MetaLeft");
  await expect.poll(() => heldModifiers(page), { message: "Command should be released" }).toBe(0);
});

test("opening the OCR overlay releases held keys", async ({ page }) => {
  await page.keyboard.down("MetaLeft");
  await page.keyboard.down("ShiftLeft");
  await expect.poll(() => heldModifiers(page)).toBe(META_LEFT | SHIFT_LEFT);
  await page.keyboard.press("KeyO");
  await expect(page.getByText("Drag to select text")).toBeVisible();

  await expect.poll(() => heldModifiers(page), { message: "modifiers should be released" }).toBe(0);
});

// macOS can swallow the keyup of a system shortcut such as Cmd+Shift+4
test("the next event without Command releases it after a lost keyup", async ({ page }) => {
  const video = page.locator("video").first();

  await page.keyboard.down("MetaLeft");
  await expect.poll(() => heldModifiers(page)).toBe(META_LEFT);
  await video.dispatchEvent("pointermove");
  await expect.poll(() => heldModifiers(page), { message: "pointermove should release" }).toBe(0);

  await page.keyboard.down("MetaLeft");
  await expect.poll(() => heldModifiers(page)).toBe(META_LEFT);
  await video.dispatchEvent("keydown", { code: "ShiftLeft", key: "Shift", shiftKey: true });
  await expect
    .poll(() => heldModifiers(page), { message: "keydown should release" })
    .toBe(SHIFT_LEFT);

  await video.dispatchEvent("keyup", { code: "ShiftLeft", key: "Shift" });
  await expect.poll(() => heldModifiers(page)).toBe(0);
});

// the paste panel stops the keyups of its text field before they reach the document
test("left Command is released inside the paste panel", async ({ page }) => {
  await page.keyboard.down("MetaLeft");
  await expect.poll(() => heldModifiers(page)).toBe(META_LEFT);
  await page.getByRole("button", { name: "Paste text", exact: true }).first().click();
  await page.locator("[role=dialog] textarea").focus();
  await page.keyboard.up("MetaLeft");

  await expect.poll(() => heldModifiers(page), { message: "Command should be released" }).toBe(0);
});
