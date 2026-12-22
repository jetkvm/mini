import { RefObject, useEffect, useRef } from "react";

import { cx } from "@/cva.config";
import { createVideoScaler } from "@/utils/videoScaler";
import { useRTCStore } from "@hooks/stores";

// The backlog grows by the time that drawing takes beyond a frame's 33 ms, and shrinks again when
// it takes less. At 50 ms a frame, the drawing ends after nine seconds. A computer that sleeps
// in the middle of a frame counts as one second.
const frameDuration = 33;
const maxDuration = 1000;
const maxBacklog = 3000;

// Only Chromium-based browsers have this in a page.
declare const MediaStreamTrackProcessor:
  | undefined
  | (new (init: { track: MediaStreamTrack; maxBufferSize: number }) => {
      readable: ReadableStream<VideoFrame>;
    });

// The browser would resample, and so blur, anything that isn't on whole screen pixels.
function visibleSpan(start: number, length: number, layerStart: number, layerLength: number) {
  const ratio = window.devicePixelRatio;
  const total = Math.round(length * ratio);
  const first = Math.round(start * ratio);
  const from = Math.max(0, Math.floor(layerStart * ratio) - first);
  const end = Math.min(total, Math.ceil((layerStart + layerLength) * ratio) - first);
  const count = end - from;
  return {
    span: { total, from, count },
    offset: `${(first + from) / ratio - layerStart}px`,
    length: `${count / ratio}px`,
  };
}

function drawTrack(track: MediaStreamTrack, video: HTMLVideoElement, layer: HTMLElement) {
  const canvas = document.createElement("canvas");
  canvas.className = "absolute";
  const abort = new AbortController();
  const { signal } = abort;
  let scaler: ReturnType<typeof createVideoScaler> | undefined;
  let loaded: { width: number; height: number } | undefined;

  const stop = () => {
    abort.abort();
    canvas.remove();
    scaler?.release();
    scaler = undefined;
  };
  const giveUp = (reason: unknown) => {
    if (signal.aborted) return;
    console.info("The browser scales the video itself:", reason);
    stop();
  };
  const start = () => {
    try {
      scaler = createVideoScaler(canvas);
    } catch (error) {
      giveUp(error);
    }
  };
  const onContextLost = (event: Event) => {
    // Without this, the browser doesn't restore the context.
    event.preventDefault();
    canvas.remove();
    scaler = undefined;
    loaded = undefined;
  };
  canvas.addEventListener("webglcontextlost", onContextLost, { signal });
  canvas.addEventListener("webglcontextrestored", start, { signal });

  const draw = () => {
    if (!scaler || !loaded || document.hidden) return false;
    const { width, height } = loaded;
    const box = video.getBoundingClientRect();
    const bounds = layer.getBoundingClientRect();
    const scale = Math.min(box.width / width, box.height / height);
    const left = box.left + (box.width - width * scale) / 2;
    const top = box.top + (box.height - height * scale) / 2;
    const columns = visibleSpan(left, width * scale, bounds.left, bounds.width);
    const rows = visibleSpan(top, height * scale, bounds.top, bounds.height);
    const unscaled = columns.span.total === width && rows.span.total === height;
    if (unscaled || columns.span.count <= 0 || rows.span.count <= 0) {
      canvas.remove();
      return false;
    }
    scaler.draw(width, height, columns.span, rows.span);
    canvas.style.left = columns.offset;
    canvas.style.top = rows.offset;
    canvas.style.width = columns.length;
    canvas.style.height = rows.length;
    if (!canvas.isConnected) layer.append(canvas);
    return true;
  };

  let backlog = 0;
  const show = async (frame: VideoFrame) => {
    if (!scaler) return;
    const started = performance.now();
    // A source that only sends changes may have no other frame to give when the page is
    // resized or comes back into view, so this one is kept even if it isn't drawn now.
    scaler.load(frame);
    loaded = { width: frame.displayWidth, height: frame.displayHeight };
    if (!draw()) return;
    await scaler.finish();
    const duration = Math.min(performance.now() - started, maxDuration);
    backlog = Math.max(0, backlog + duration - frameDuration);
    if (backlog > maxBacklog) throw new Error("drawing takes too long");
  };
  const run = async () => {
    // With a buffer of one, the next frame is always the newest.
    const frames = new MediaStreamTrackProcessor!({ track, maxBufferSize: 1 }).readable.getReader();
    signal.addEventListener("abort", () => void frames.cancel());
    start();
    for (;;) {
      const { value: frame } = await frames.read();
      if (!frame) return;
      await show(frame).finally(() => frame.close());
    }
  };

  const resized = new ResizeObserver(draw);
  resized.observe(video);
  resized.observe(layer, { box: "device-pixel-content-box" });
  // Pinch zoom moves the video element through its style.
  const restyled = new MutationObserver(draw);
  restyled.observe(video, { attributeFilter: ["style"] });
  video.addEventListener("transitionend", draw, { signal });
  document.addEventListener("visibilitychange", draw, { signal });
  signal.addEventListener("abort", () => {
    resized.disconnect();
    restyled.disconnect();
  });
  run().catch(giveUp);
  return stop;
}

// The video element stays underneath for input, and in view where the browser cannot draw.
export default function ScaledVideo({
  video,
  hidden,
  filter,
}: {
  video: RefObject<HTMLVideoElement | null>;
  hidden: boolean;
  filter?: string;
}) {
  const layer = useRef<HTMLDivElement>(null);
  const track = useRTCStore(state => state.mediaStream?.getVideoTracks()[0]);

  useEffect(() => {
    if (typeof MediaStreamTrackProcessor === "undefined") return;
    if (!track || !video.current || !layer.current) return;
    return drawTrack(track, video.current, layer.current);
  }, [track, video]);

  return (
    <div
      ref={layer}
      aria-hidden
      data-testid="scaled-video"
      style={{ filter }}
      className={cx(
        "pointer-events-none absolute inset-0 overflow-hidden transition-opacity duration-500 ease-[cubic-bezier(0.23,1,0.32,1)]",
        { "opacity-0": hidden },
      )}
    />
  );
}
