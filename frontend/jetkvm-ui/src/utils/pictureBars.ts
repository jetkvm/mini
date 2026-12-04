// The part of an HDMI picture that the target's own screen fills. A tablet or
// phone that mirrors its screen leaves black bars at the sides or above and
// below, and a position on its screen is a position in that part. The screen
// can have any size, and turns.

export interface PictureArea {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

export const FULL_PICTURE: PictureArea = { left: 0, top: 0, right: 1, bottom: 1 };

// The middle part of a picture outside of which it is black, as fractions.
export interface LitPart {
  width: number;
  height: number;
  // Much of its edge towards the bars is lit, as a screen's edge is. The edge
  // of a status bar on a black app is not.
  exact: boolean;
}

// What the pictures so far showed. A shape is a width by height.
export interface ScreenState {
  shape: number | null;
  exact: boolean;
  // The picture is a new one, maybe of another screen.
  fresh: boolean;
  last: LitPart | null;
}

export const NO_SCREEN: ScreenState = { shape: null, exact: false, fresh: true, last: null };

// HDMI black, with the noise of the encoder.
const BLACK = 24;
const EDGE_LIT = 0.25;
// Two columns of a 640 pixel sample, for the blur of a scaled edge.
const BLUR = 0.004;
// How much of its screen a lit part has to fill to stand for it. A status bar
// ends some 2 % from the edge.
const FILLED = 0.95;

// Common screens, in landscape: only for a lit part that is not exact, which is
// a little smaller than its screen.
const SCREENS = [4 / 3, 2388 / 1668, 2360 / 1640, 2420 / 1668, 2266 / 1488, 16 / 9, 2532 / 1170];
const SHAPES = [...SCREENS.map(shape => 1 / shape), ...SCREENS];

// The bars of a mirrored screen have one size on both sides, so the smaller
// one counts and more black on the other side is content.
function litSpan(counts: Uint16Array, cross: number): { part: number; exact: boolean } {
  const { length } = counts;
  let bar = 0;
  while (bar < length / 2 && !counts[bar] && !counts[length - 1 - bar]) bar++;
  const edge = [bar, bar + 1, length - 1 - bar, length - 2 - bar].map(index => counts[index] ?? 0);
  return { part: 1 - (2 * bar) / length, exact: Math.max(...edge) >= cross * EDGE_LIT };
}

// The lit part of an RGBA picture, or null when all of it is black.
export function litPart(rgba: Uint8ClampedArray, width: number, height: number): LitPart | null {
  const columns = new Uint16Array(width);
  const rows = new Uint16Array(height);
  for (let y = 0, at = 0; y < height; y++) {
    for (let x = 0; x < width; x++, at += 4) {
      if (rgba[at] > BLACK || rgba[at + 1] > BLACK || rgba[at + 2] > BLACK) {
        columns[x]++;
        rows[y]++;
      }
    }
  }
  const across = litSpan(columns, height);
  const down = litSpan(rows, width);
  if (across.part <= 0 || down.part <= 0) return null;
  const exact = across.part <= down.part ? across.exact : down.exact;
  return { width: across.part, height: down.part, exact };
}

// The area that a screen of that shape fills in a picture of that aspect.
export function screenArea(shape: number | null, aspect: number): PictureArea {
  if (!shape) return FULL_PICTURE;
  const bar = shape < aspect ? (1 - shape / aspect) / 2 : (1 - aspect / shape) / 2;
  return shape < aspect
    ? { left: bar, top: 0, right: 1 - bar, bottom: 1 }
    : { left: 0, top: bar, right: 1, bottom: 1 - bar };
}

function fits(lit: LitPart, shape: number, aspect: number): boolean {
  const area = screenArea(shape, aspect);
  return lit.width <= area.right - area.left + BLUR && lit.height <= area.bottom - area.top + BLUR;
}

function fills(lit: LitPart, shape: number, aspect: number): boolean {
  const area = screenArea(shape, aspect);
  return (
    fits(lit, shape, aspect) &&
    lit.width >= (area.right - area.left) * FILLED &&
    lit.height >= (area.bottom - area.top) * FILLED
  );
}

// The shape that the lit part itself has. It reaches the picture's edge in one
// direction; one that does not is content.
function litShape(lit: LitPart, aspect: number): number | null {
  if (Math.max(lit.width, lit.height) < FILLED) return null;
  return lit.width <= lit.height ? lit.width * aspect : aspect / lit.height;
}

function commonShape(lit: LitPart, aspect: number): number | null {
  const area = (shape: number) => Math.min(shape / aspect, aspect / shape);
  const found = [...SHAPES, aspect].filter(shape => fills(lit, shape, aspect));
  return found.length ? found.reduce((a, b) => (area(b) < area(a) ? b : a)) : null;
}

const similar = (a: LitPart, b: LitPart) =>
  Math.abs(a.width - b.width) <= BLUR && Math.abs(a.height - b.height) <= BLUR;

// The state after one more picture. Content inside the known screen says
// nothing: an app can be black at its edges. It changes when a picture is lit
// outside of it, when the lit part is the same screen turned, and when a new
// picture shows another screen. Two pictures have to agree, because a turn is
// animated.
export function nextScreen(state: ScreenState, lit: LitPart | null, aspect: number): ScreenState {
  const next = { ...state, last: lit };
  if (!lit || !state.last || !similar(lit, state.last)) return next;
  const own = litShape(lit, aspect);
  if (!own) return next;
  const exact = lit.exact && state.last.exact;
  const found = exact ? own : commonShape(lit, aspect);
  const adopt = (shape: number | null, isExact: boolean): ScreenState =>
    shape ? { shape, exact: isExact, fresh: false, last: lit } : next;

  if (!state.shape) return adopt(found, exact);
  if (fills(lit, state.shape, aspect)) {
    return exact && !state.exact ? adopt(own, true) : { ...next, fresh: false };
  }
  const turned = 1 / state.shape;
  if (fills(lit, turned, aspect)) return adopt(turned, state.exact);
  if (!fits(lit, state.shape, aspect)) return adopt(found ?? own, exact);
  return state.fresh && exact ? adopt(own, true) : next;
}

// A position in the picture (0 to 1) as a position in the area.
export function inArea(area: PictureArea, x: number, y: number): [number, number] {
  const clamp = (value: number) => Math.min(Math.max(value, 0), 1);
  return [
    clamp((x - area.left) / (area.right - area.left)),
    clamp((y - area.top) / (area.bottom - area.top)),
  ];
}
