import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";

import { chromium } from "playwright";
import { rolldown } from "rolldown";

const ui = fileURLToPath(new URL("../", import.meta.url));
const entry = `${ui}tests/scaled-video-entry.tsx`;
const modules = {
  "\0stores": `
    import { useSyncExternalStore } from "react";
    let mediaStream = null;
    let changed = () => {};
    export const setStream = stream => { mediaStream = stream; changed(); };
    const subscribe = listener => { changed = listener; return () => {}; };
    export const useRTCStore = selector =>
      useSyncExternalStore(subscribe, () => selector({ mediaStream }));
  `,
  [entry]: `
    import { createElement, useRef } from "react";
    import { createRoot } from "react-dom/client";
    import { flushSync } from "react-dom";
    import ScaledVideo from "../src/components/ScaledVideo.tsx";
    import { createVideoScaler } from "../src/utils/videoScaler.ts";
    import { setStream } from "@hooks/stores";
    function View() {
      const video = useRef(null);
      return createElement("div", { id: "view" },
        createElement("video", { ref: video, autoPlay: true, muted: true, playsInline: true }),
        createElement(ScaledVideo, { video, hidden: false }));
    }
    const mount = () => {
      const root = createRoot(document.getElementById("root"));
      flushSync(() => root.render(createElement(View)));
    };
    Object.assign(window, { createVideoScaler, setStream, mount });
  `,
};
const bundle = await rolldown({
  input: entry,
  transform: { define: { "process.env.NODE_ENV": '"production"' } },
  plugins: [
    {
      name: "scaled-video-fixture",
      resolveId(source) {
        if (source === entry) return entry;
        if (source === "@hooks/stores") return "\0stores";
        if (source.startsWith("@/")) return `${ui}src/${source.slice(2)}.ts`;
      },
      load: id => modules[id],
    },
  ],
});
const { output } = await bundle.generate({ format: "iife" });
await bundle.close();

const html = `<!doctype html>
<style>
  body { margin: 0 }
  #view { position: relative; width: 100px; height: 80px; margin: 7px 11px; overflow: hidden }
  video { display: block; width: 100%; height: 100%; object-fit: contain; transition: scale 100ms }
  .small { scale: 0.5 }
  [data-testid="scaled-video"] { position: absolute; inset: 0; overflow: hidden }
  canvas { position: absolute }
</style>
<div id="root"></div>`;

const browser = await chromium.launch({
  executablePath: process.env.CHROME_BIN,
  args: ["--no-sandbox", "--use-angle=swiftshader", "--enable-unsafe-swiftshader"],
});

async function open({ scale = 1, before } = {}) {
  const page = await browser.newPage({ deviceScaleFactor: scale });
  page.on("pageerror", error => console.error(error));
  // Not a secure context, like the page that a Mini serves.
  await page.route("**/*", route => route.fulfill({ contentType: "text/html", body: html }));
  await page.addInitScript(() => {
    const { texImage2D } = WebGL2RenderingContext.prototype;
    window.isRejected = () => false;
    WebGL2RenderingContext.prototype.texImage2D = function (...args) {
      const tooWide = [args[0], 0, this.RGBA, 1 << 20, 1, 0, this.RGBA, this.UNSIGNED_BYTE, null];
      texImage2D.apply(this, isRejected(args.at(-1)) ? tooWide : args);
    };
  });
  if (before) await page.addInitScript(before);
  await page.goto("http://mini.test/");
  await page.addScriptTag({ content: output[0].code });
  await page.evaluate(() => {
    // Limited-range BT.601, as the Mini describes its stream.
    window.frameOf = (width, height, colorAt) => {
      const bytes = new Uint8ClampedArray((width * height * 3) / 2);
      for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
          const [r, g, b] = colorAt(x, y).map(channel => channel / 255);
          const luma = 0.299 * r + 0.587 * g + 0.114 * b;
          bytes[y * width + x] = 16 + 219 * luma;
          if (x % 2 || y % 2) continue;
          const chroma = width * height + (y * width) / 2 + x;
          bytes[chroma] = 128 + (224 * (b - luma)) / 1.772;
          bytes[chroma + 1] = 128 + (224 * (r - luma)) / 1.402;
        }
      }
      return new VideoFrame(bytes, {
        format: "NV12",
        codedWidth: width,
        codedHeight: height,
        timestamp: 0,
        colorSpace: {
          matrix: "smpte170m",
          primaries: "bt709",
          transfer: "iec61966-2-1",
          fullRange: false,
        },
      });
    };

    const whole = total => ({ total, from: 0, count: total });
    window.drawing = (frame, ...spans) => {
      const canvas = document.createElement("canvas");
      const scaler = createVideoScaler(canvas);
      const [columns, rows] = spans.map(span => (typeof span === "number" ? whole(span) : span));
      scaler.load(frame);
      scaler.draw(frame.displayWidth, frame.displayHeight, columns, rows);
      const { width, height } = canvas;
      const bytes = new Uint8Array(width * height * 4);
      const gl = canvas.getContext("webgl2");
      gl.readPixels(0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, bytes);
      return (x, y) => {
        const index = ((height - 1 - y) * width + x) * 4;
        return [...bytes.subarray(index, index + 3)];
      };
    };
  });
  return page;
}

async function play(page, interval = 100) {
  await page.evaluate(interval => {
    mount();
    window.connect = () => {
      const track = new MediaStreamTrackGenerator({ kind: "video" });
      const writer = track.writable.getWriter();
      window.send = colorAt => void writer.write(frameOf(64, 36, colorAt));
      clearInterval(window.sending);
      window.resume = () => (window.sending = setInterval(send, interval, x => [4 * x, 99, 180]));
      resume();
      const stream = new MediaStream([track]);
      document.querySelector("video").srcObject = stream;
      setStream(stream);
    };
    connect();
  }, interval);
}

const gaveUp = page =>
  page.waitForEvent("console", message =>
    message.text().startsWith("The browser scales the video itself"),
  );

const canvas = '[data-testid="scaled-video"] canvas';
const place = page =>
  page.evaluate(selector => {
    const element = document.querySelector(selector);
    const { x, y, width, height } = element.getBoundingClientRect();
    const onScreen = [x, y, width, height].map(
      value => Math.round(value * devicePixelRatio * 10) / 10,
    );
    return { onScreen, size: [element.width, element.height] };
  }, canvas);

try {
  const page = await open();

  const lines = await page.evaluate(() => {
    const colorAt = x => (x % 8 === 3 ? [64, 64, 64] : [192, 192, 192]);
    const shown = (width, height) => {
      const at = drawing(frameOf(320, 180, colorAt), width, height);
      const row = Array.from({ length: width }, (_, x) => at(x, height >> 1)[1]);
      const contrasts = [];
      for (let x = 11; x < 312; x += 8) {
        const middle = Math.round(((x + 0.5) * width) / 320 - 0.5);
        contrasts.push((192 - Math.min(...row.slice(middle - 1, middle + 2))) / 128);
      }
      return { row, contrast: Math.min(...contrasts) };
    };
    return { larger: shown(504, 283), smaller: shown(151, 85), double: shown(640, 360) };
  });
  const { larger, smaller, double } = lines;
  assert.ok(larger.contrast > 0.85, `at 1.575x, a line keeps ${larger.contrast} of its contrast`);
  assert.ok(smaller.contrast > 0.25, `at 0.47x, a line keeps ${smaller.contrast} of its contrast`);
  const [darkest, brightest] = [Math.min(...larger.row), Math.max(...larger.row)];
  assert.ok(darkest >= 63 && brightest <= 193, `halos: ${darkest} to ${brightest}`);
  const doubled = Array.from({ length: 640 }, (_, x) => ((x >> 1) % 8 === 3 ? 64 : 192));
  assert.ok(
    double.row.every((value, x) => Math.abs(value - doubled[x]) <= 1),
    `at twice the size: ${double.row.slice(0, 16)}`,
  );

  const colorError = await page.evaluate(() => {
    const colors = ["f00", "0f0", "00f", "fff", "000", "888", "3c5", "f43"].map(color =>
      [...color].map(digit => 17 * parseInt(digit, 16)),
    );
    const frame = frameOf(256, 32, x => colors[x >> 5]);
    const at = drawing(frame, 384, 48);
    const context = document.createElement("canvas").getContext("2d");
    context.drawImage(frame, 0, 0);
    const errors = colors.flatMap((_, i) => {
      const browsers = context.getImageData(32 * i + 16, 16, 1, 1).data;
      return at(48 * i + 24, 24).map((value, channel) => Math.abs(value - browsers[channel]));
    });
    return Math.max(...errors);
  });
  assert.ok(colorError <= 2, `a color is ${colorError} away from the browser's`);

  const differences = await page.evaluate(() => {
    const colorAt = (x, y) => [(x * 37) % 256, (y * 53) % 256, (x * y) % 256];
    const all = drawing(frameOf(320, 180, colorAt), 500, 281);
    const columns = { total: 500, from: 123, count: 200 };
    const rows = { total: 281, from: 45, count: 90 };
    const part = drawing(frameOf(320, 180, colorAt), columns, rows);
    let count = 0;
    for (let y = 0; y < 90; y++) {
      for (let x = 0; x < 200; x++) {
        if (String(part(x, y)) !== String(all(x + 123, y + 45))) count++;
      }
    }
    return count;
  });
  assert.equal(differences, 0, "a part of the picture differs from the same part of the whole");
  await page.close();

  // Its clock stands still, so that the drawing goes on however slow this machine is.
  const recorded = `{
    performance.now = () => 0;
    const { drawArrays } = WebGL2RenderingContext.prototype;
    WebGL2RenderingContext.prototype.drawArrays = function (...args) {
      drawArrays.apply(this, args);
      if (this.getParameter(this.FRAMEBUFFER_BINDING)) return;
      const pixel = new Uint8Array(4);
      const { width, height } = this.canvas;
      this.readPixels(width >> 1, height >> 1, 1, 1, this.RGBA, this.UNSIGNED_BYTE, pixel);
      window.middle = pixel[1];
    };
  }`;
  const live = await open({ scale: 1.5, before: recorded });
  await play(live);
  const drawnAt = async (onScreen, message) => {
    const [, , width, height] = onScreen;
    await live.waitForFunction(
      ([selector, width, height]) => {
        const element = document.querySelector(selector);
        return element?.width === width && element.height === height;
      },
      [canvas, width, height],
    );
    assert.deepEqual(await place(live), { onScreen, size: [width, height] }, message);
  };
  // In CSS pixels, the picture is 100 x 56.25 at (11, 18.875).
  const whole = [17, 28, 150, 84];
  await drawnAt(whole, "the whole picture");

  // From here on, the source sends nothing new, like a screen on which nothing changes.
  await live.evaluate(async () => {
    clearInterval(sending);
    await new Promise(resolve => setTimeout(resolve, 300));
  });
  const restyle = style =>
    live.evaluate(style => Object.assign(document.querySelector("video").style, style), style);
  await restyle({ transformOrigin: "0 0", transform: "translate(-60px, -80px) scale(3)" });
  // The view covers screen pixels 16.5 to 166.5 and 10.5 to 130.5.
  await drawnAt([16, 10, 151, 121], "a zoomed picture fills the view");
  await restyle({ transform: "" });
  await drawnAt(whole, "no longer zoomed");

  await live.evaluate(() => {
    const video = document.querySelector("video");
    video.classList.add("small");
    const [transition] = video.getAnimations();
    transition.pause();
    transition.currentTime = 50;
  });
  await live.waitForFunction(selector => {
    const drawn = document.querySelector(selector).getBoundingClientRect();
    const { width } = document.querySelector("video").getBoundingClientRect();
    return width > 51 && width < 99 && Math.abs(drawn.width - width) < 1;
  }, canvas);
  await live.evaluate(() => document.querySelector("video").getAnimations()[0].play());
  await drawnAt([17, 19, 75, 42], "the end of a transition");
  await live.evaluate(() => document.querySelector("video").classList.remove("small"));
  await drawnAt(whole, "the end of the transition back");

  const sizeOf = scale => ({ width: `${(64 * scale) / 1.5}px`, height: `${(36 * scale) / 1.5}px` });
  await restyle(sizeOf(1));
  await live.waitForSelector(canvas, { state: "detached" });
  await restyle(sizeOf(2));
  await drawnAt([17, 11, 128, 72], "twice the size, smoothed by the browser");
  await restyle({ imageRendering: "pixelated" });
  await live.waitForSelector(canvas, { state: "detached" });
  await restyle({ transform: "scale(1.1)" });
  await drawnAt([17, 11, 141, 79], "zoomed from twice the size");
  await restyle({ transform: "", imageRendering: "", width: "", height: "" });
  await drawnAt(whole, "scaled again after its actual size");

  for (let loss = 0; loss < 5; loss++) {
    await live.evaluate(selector => {
      const gl = document.querySelector(selector).getContext("webgl2");
      window.context = gl.getExtension("WEBGL_lose_context");
      context.loseContext();
      window.middle = undefined;
    }, canvas);
    await live.waitForSelector(canvas, { state: "detached" });
    await live.evaluate(() => context.restoreContext());
    await live.waitForSelector(canvas, { state: "attached" });
    assert.ok(Math.abs((await live.evaluate(() => middle)) - 99) <= 2, "the same picture again");
  }

  await live.evaluate(async () => {
    let hidden = true;
    Object.defineProperty(document, "hidden", { get: () => hidden });
    send(() => [40, 40, 40]);
    await new Promise(resolve => setTimeout(resolve, 300));
    window.whileHidden = middle;
    hidden = false;
    document.dispatchEvent(new Event("visibilitychange"));
  });
  assert.ok((await live.evaluate(() => whileHidden)) > 41, "a hidden page draws nothing");
  await live.waitForFunction(() => Math.abs(middle - 40) <= 1);
  await live.evaluate(() => resume());

  await live.evaluate(selector => {
    window.old = document.querySelector(selector);
    connect();
  }, canvas);
  const replaced = selector => {
    const all = document.querySelectorAll(selector);
    return all.length === 1 && all[0] !== window.old;
  };
  await live.waitForFunction(replaced, canvas);

  await live.evaluate(async () => {
    clearInterval(sending);
    await new Promise(resolve => setTimeout(resolve, 300));
    for (const gray of [40, 80, 120, 160, 200]) send(() => [gray, gray, gray]);
  });
  await live.waitForFunction(() => Math.abs(middle - 200) <= 1);

  const resized = gaveUp(live);
  await live.evaluate(async () => {
    await new Promise(resolve => setTimeout(resolve, 300));
    window.isRejected = source => source === null;
  });
  await restyle({ width: "80px" });
  await resized;
  assert.equal(await live.locator(canvas).count(), 0, "a size that the GPU rejects");
  await live.close();

  const rejectedAfter = count =>
    `let left = ${count}; isRejected = source => source instanceof VideoFrame && left-- <= 0`;
  const cannotDraw = {
    "no WebGL": { before: "HTMLCanvasElement.prototype.getContext = () => null" },
    "a GPU that rejects every frame": { before: rejectedAfter(0) },
    "a GPU that rejects a later frame": { before: rejectedAfter(3) },
    "a GPU that hangs": {
      before: "WebGL2RenderingContext.prototype.clientWaitSync = () => 0x911b",
    },
    "a GPU that is slower than the stream": {
      interval: 8,
      before: `{
        const { clientWaitSync } = WebGL2RenderingContext.prototype;
        const asked = new WeakMap();
        WebGL2RenderingContext.prototype.clientWaitSync = function (sync, ...args) {
          if (!asked.has(sync)) asked.set(sync, performance.now());
          const isDrawing = performance.now() - asked.get(sync) < 25;
          return isDrawing ? this.TIMEOUT_EXPIRED : clientWaitSync.call(this, sync, ...args);
        };
      }`,
    },
  };
  await Promise.all(
    Object.entries(cannotDraw).map(async ([reason, { before, interval }]) => {
      const page = await open({ before });
      const ended = gaveUp(page);
      await play(page, interval);
      await ended;
      assert.equal(await page.locator(canvas).count(), 0, `${reason}: the canvas is gone`);
      assert.ok(await page.locator("video").isVisible());
      await page.close();
    }),
  );

  const other = await open({ before: "delete window.MediaStreamTrackProcessor" });
  await play(other);
  await other.waitForTimeout(500);
  assert.equal(await other.locator(canvas).count(), 0, "a browser without a track processor");
  await other.close();
} finally {
  await browser.close();
}
console.log(
  "scaled video: OK (lines, colors, zoomed part, placement, still picture, recovery, fallback)",
);
