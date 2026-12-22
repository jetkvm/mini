type Report = (x: number, y: number, buttons: number) => void;

const MAX = 32767;
const LEFT = 1;
const RIGHT = 2;
const SWIPE_STEP = Math.round(MAX * 0.08);
// Hosts start edge gestures from a contact at the border.
const EDGE = Math.round(MAX * 0.04);
// Android computes the fling from the last 100 ms before the release.
const SWIPE_IDLE_MS = 150;
// Android opens menus after 400 to 500 ms and starts a drag later.
const LONG_PRESS_MS = 550;

const inside = (value: number) => value >= EDGE && value <= MAX - EDGE;
const clamp = (value: number) => Math.max(EDGE, Math.min(MAX - EDGE, value));

/** Turns mouse input that a touch screen does not have into finger gestures. */
export function createTouchPointer(report: Report) {
  let pointer = { x: MAX / 2, y: MAX / 2 };
  let finger: { x: number; y: number } | null = null;
  let buttons = 0;
  let timer: ReturnType<typeof setTimeout> | undefined;

  const lift = () => {
    clearTimeout(timer);
    if (!finger) return;
    report(finger.x, finger.y, 0);
    finger = null;
  };
  const liftAfter = (ms: number) => {
    clearTimeout(timer);
    timer = setTimeout(lift, ms);
  };
  const press = (x: number, y: number) => {
    finger = { x: Math.round(x), y: Math.round(y) };
    report(finger.x, finger.y, LEFT);
  };

  return {
    lift,
    move(x: number, y: number, next: number) {
      const pressed = next & ~buttons;
      buttons = next;
      pointer = { x, y };
      if (next & LEFT) {
        lift();
        report(x, y, LEFT);
      } else if (pressed & RIGHT) {
        lift();
        press(x, y);
        liftAfter(LONG_PRESS_MS);
      } else if (!finger) {
        report(x, y, 0);
      }
    },
    /** Positive steps scroll up and right, as in a HID wheel report. */
    wheel(stepsY: number, stepsX: number) {
      if (buttons) return;
      const dx = -stepsX * SWIPE_STEP;
      const dy = stepsY * SWIPE_STEP;
      if (finger && !(inside(finger.x + dx) && inside(finger.y + dy))) lift();
      if (!finger) press(clamp(pointer.x), clamp(pointer.y));
      const from = finger!;
      finger = { x: Math.round(clamp(from.x + dx)), y: Math.round(clamp(from.y + dy)) };
      report(finger.x, finger.y, LEFT);
      liftAfter(SWIPE_IDLE_MS);
    },
  };
}
