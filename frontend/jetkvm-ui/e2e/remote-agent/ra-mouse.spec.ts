import type { Page } from "@playwright/test";
import { test, expect } from "../helpers/test";
import { callJsonRpc, sendWheel, waitForWebRTCReady } from "../helpers";
import { type MouseEvent as RAMouseEvent } from "./remote-agent";
import { agent, registerSharedSession } from "./shared";

test.describe.configure({ mode: "serial" });

let sharedPage: Page;
registerSharedSession(page => (sharedPage = page));

test.describe("Remote Host Agent: mouse", () => {
  // ═══════════════════════════════════════════
  // MOUSE: BLUR DOES NOT JUMP TO TOP-LEFT
  // ═══════════════════════════════════════════

  test("mouse: window blur releases buttons without moving cursor", async () => {
    // Move mouse to center of the video element via a real mousemove event
    // so that useMouse's lastAbsPos is updated through the normal code path.
    const video = sharedPage.locator("video");
    const box = await video.boundingBox();
    expect(box).not.toBeNull();

    const centerX = box!.x + box!.width / 2;
    const centerY = box!.y + box!.height / 2;

    // Move to center — this triggers the real absMouseMoveHandler
    await sharedPage.mouse.move(centerX, centerY);
    await new Promise(r => setTimeout(r, 100));

    // Clear events, then dispatch blur
    await agent!.clearMouseEvents();
    await sharedPage.evaluate(() => window.dispatchEvent(new Event("blur")));
    await new Promise(r => setTimeout(r, 200));

    // Collect any mouse events that were sent on blur
    const events = await agent!.getMouseEvents();
    const absEvents = events.filter(ev => ev.type === "mouse_move_abs");

    // If any abs mouse events were sent, none should be at (0, 0)
    for (const ev of absEvents) {
      expect(
        ev.x > 100 || ev.y > 100,
        `Blur should not move cursor to origin, got (${ev.x}, ${ev.y})`,
      ).toBe(true);
    }
  });

  // ═══════════════════════════════════════════
  // MOUSE: WHEEL SCROLL (VERTICAL + HORIZONTAL)
  // ═══════════════════════════════════════════

  test("mouse: vertical and horizontal wheel scroll", async () => {
    const REL_WHEEL = 0x08;
    const REL_HWHEEL = 0x06;

    // Vertical scroll
    await agent!.clearMouseEvents();
    await sendWheel(sharedPage, 1, 0);
    const vWheel = await agent!.waitForMouseEvent(
      ev => ev.type === "mouse_move_rel" && ev.code === REL_WHEEL,
      3000,
    );
    expect(vWheel.length, "Vertical wheel event should be received").toBeGreaterThan(0);
    expect(vWheel[0].value, "Positive wheelY scrolls up").toBe(1);

    // Horizontal scroll
    await agent!.clearMouseEvents();
    await sendWheel(sharedPage, 0, 1);
    const hWheel = await agent!.waitForMouseEvent(
      ev => ev.type === "mouse_move_rel" && ev.code === REL_HWHEEL,
      3000,
    );
    expect(hWheel.length, "Horizontal wheel event should be received").toBeGreaterThan(0);
    expect(hWheel[0].value, "Positive wheelX scrolls right").toBe(1);

    // Both axes simultaneously
    await agent!.clearMouseEvents();
    await sendWheel(sharedPage, -1, 1);
    const bothV = await agent!.waitForMouseEvent(
      ev => ev.type === "mouse_move_rel" && ev.code === REL_WHEEL,
      3000,
    );
    expect(bothV.length, "Vertical wheel in combined event").toBeGreaterThan(0);
    expect(bothV[0].value, "Negative wheelY scrolls down").toBe(-1);
    const bothH = await agent!.waitForMouseEvent(
      ev => ev.type === "mouse_move_rel" && ev.code === REL_HWHEEL,
      3000,
    );
    expect(bothH.length, "Horizontal wheel in combined event").toBeGreaterThan(0);
    expect(bothH[0].value, "Positive wheelX scrolls right").toBe(1);
  });

  test("mouse: relative mode gives the target computer the relative mouse only", async () => {
    test.setTimeout(120_000);
    const REL_X = 0x00;
    const original = (await callJsonRpc(sharedPage, "getUsbDevices")) as Record<string, boolean>;
    try {
      await sharedPage.goto("/settings/mouse", { waitUntil: "networkidle" });
      await waitForWebRTCReady(sharedPage);
      await sharedPage.getByTestId("mouse-mode-relative").click();
      await agent!.waitForInputDevices(["keyboard", "relative_mouse"], 30_000);
      expect(await callJsonRpc(sharedPage, "getUsbDevices")).toEqual({
        ...original,
        absolute_mouse: false,
        relative_mouse: true,
      });

      let moves: RAMouseEvent[] = [];
      const deadline = Date.now() + 10_000;
      while (moves.length === 0 && Date.now() < deadline) {
        await agent!.clearMouseEvents();
        await callJsonRpc(sharedPage, "relMouseReport", { dx: 10, dy: 0, buttons: 0 });
        moves = await agent!
          .waitForMouseEvent(ev => ev.type === "mouse_move_rel" && ev.code === REL_X, 2000)
          .catch(() => []);
      }
      expect(moves.length, "the target computer gets a relative move").toBeGreaterThan(0);
      expect(moves[0].value).toBe(10);

      await expect(sharedPage.getByTestId("mouse-mode-absolute")).toBeEnabled({ timeout: 30_000 });
      await sharedPage.getByTestId("mouse-mode-absolute").click();
      await agent!.waitForInputDevices(["keyboard", "absolute_mouse"], 30_000);
      expect(await callJsonRpc(sharedPage, "getUsbDevices")).toEqual(original);
    } finally {
      const now = await callJsonRpc(sharedPage, "getUsbDevices");
      if (JSON.stringify(now) !== JSON.stringify(original)) {
        await callJsonRpc(sharedPage, "setUsbDevices", { devices: original }, 30_000);
        await agent!.waitForInputDevices(["keyboard", "absolute_mouse"], 30_000);
      }
      await sharedPage.goto("/", { waitUntil: "networkidle" });
      await waitForWebRTCReady(sharedPage);
    }
  });
});
