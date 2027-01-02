import { ensureRpcReady, waitForVideoDimensions, waitForVideoStream, wakeDisplay } from "./helpers";
import { test, expect } from "./helpers/test";

test("A scaled video is drawn on whole screen pixels", async ({ page }) => {
  await page.goto("/", { waitUntil: "networkidle" });
  const canDraw = await page.evaluate(() => {
    const canvas = document.createElement("canvas");
    const context = canvas.getContext("webgl2", { failIfMajorPerformanceCaveat: true });
    return context !== null && "MediaStreamTrackProcessor" in window;
  });
  test.skip(!canDraw, "This browser scales the video itself");

  await ensureRpcReady(page);
  await wakeDisplay(page);
  await waitForVideoStream(page);
  const stream = await waitForVideoDimensions(page);

  const canvas = page.getByTestId("scaled-video").locator("canvas");
  for (const width of [800, 1033]) {
    await page.setViewportSize({ width, height: 700 });
    const fits = () =>
      canvas.evaluate((element: HTMLCanvasElement, stream) => {
        const ratio = window.devicePixelRatio;
        const { x, y, width, height } = element.getBoundingClientRect();
        const box = document.querySelector("video")!.getBoundingClientRect();
        const scale = Math.min(box.width / stream.width, box.height / stream.height) * ratio;
        return {
          onWholePixels: [x, y, width, height].every(
            value => Math.abs(value * ratio - Math.round(value * ratio)) < 0.01,
          ),
          size: [element.width, element.height].join("x"),
          expected: [stream.width, stream.height].map(value => Math.round(value * scale)).join("x"),
        };
      }, stream);
    await expect
      .poll(async () => {
        const { onWholePixels, size, expected } = await fits();
        return onWholePixels && size === expected;
      })
      .toBe(true);
  }
});
