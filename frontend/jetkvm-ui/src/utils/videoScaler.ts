// At 1.575x a one-pixel line keeps 94% of its contrast with plain Lanczos-3
// and 98% with this one. Narrower still, diagonals turn uneven.
const narrowing = 0.92;

// For a GPU that hangs.
const maxWait = 1000;

/** The visible part of a scaled picture, in screen pixels. */
export interface Span {
  total: number;
  from: number;
  count: number;
}

function lanczos3(x: number) {
  if (Math.abs(x) < 1e-9) return 1;
  if (Math.abs(x) >= 3) return 0;
  const angle = Math.PI * x;
  return (3 * Math.sin(angle) * Math.sin(angle / 3)) / (angle * angle);
}

// One row per screen pixel: its weights, then the first source pixel they apply to.
function scalingWeights(source: number, { total, from, count }: Span) {
  if (total % source === 0) {
    const copies = total / source;
    const rows = new Float32Array(2 * count);
    for (let i = 0; i < count; i++) rows.set([1, Math.floor((from + i) / copies)], 2 * i);
    return { taps: 1, reach: 1, rows };
  }
  const ratio = source / total;
  const width = Math.max(1, ratio) * narrowing;
  const taps = 2 * Math.ceil(3 * width);
  const rows = new Float32Array((taps + 1) * count);
  for (let i = 0; i < count; i++) {
    const center = (from + i + 0.5) * ratio - 0.5;
    const first = Math.floor(center) + 1 - taps / 2;
    const row = Array.from({ length: taps }, (_, tap) => lanczos3((first + tap - center) / width));
    const sum = row.reduce((a, b) => a + b);
    rows.set([...row.map(weight => weight / sum), first], (taps + 1) * i);
  }
  return { taps, reach: Math.ceil(width), rows };
}

const vertexShader = `#version 300 es
void main() {
  gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1);
}`;

const fragmentShader = `#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D source, weights;
uniform ivec2 along;
uniform int taps, reach, flippedHeight;
out vec4 color;

void main() {
  ivec2 pixel = ivec2(gl_FragCoord.xy);
  if (flippedHeight > 0) pixel.y = flippedHeight - 1 - pixel.y;
  ivec2 last = textureSize(source, 0) - 1;
  int n = along.x == 1 ? pixel.x : pixel.y;
  ivec2 start = pixel + along * (int(texelFetch(weights, ivec2(taps, n), 0).r) - n);
  // The filter's negative lobes would leave halos around text, so the result
  // stays within the range of the nearest source pixels.
  vec3 sum = vec3(0.0), low = vec3(1.0), high = vec3(0.0);
  for (int tap = 0; tap < taps; tap++) {
    vec3 neighbor = texelFetch(source, clamp(start + tap * along, ivec2(0), last), 0).rgb;
    sum += texelFetch(weights, ivec2(tap, n), 0).r * neighbor;
    if (abs(2 * tap + 1 - taps) < 2 * reach) {
      low = min(low, neighbor);
      high = max(high, neighbor);
    }
  }
  color = vec4(clamp(sum, low, high), 1.0);
}`;

function createProgram(gl: WebGL2RenderingContext) {
  const program = gl.createProgram();
  for (const [type, source] of [
    [gl.VERTEX_SHADER, vertexShader],
    [gl.FRAGMENT_SHADER, fragmentShader],
  ] as const) {
    const shader = gl.createShader(type)!;
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    gl.attachShader(program, shader);
  }
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program, gl.LINK_STATUS) && !gl.isContextLost()) {
    throw new Error(`video shader: ${gl.getProgramInfoLog(program)}`);
  }
  return program;
}

export function createVideoScaler(canvas: HTMLCanvasElement) {
  const gl = canvas.getContext("webgl2", {
    alpha: false,
    antialias: false,
    depth: false,
    failIfMajorPerformanceCaveat: true,
  });
  if (!gl) throw new Error("no WebGL 2 on a GPU");
  const program = createProgram(gl);
  const uniform = (name: string) => gl.getUniformLocation(program, name);
  const [along, taps, reach, flippedHeight] = ["along", "taps", "reach", "flippedHeight"].map(
    uniform,
  );
  gl.useProgram(program);
  gl.uniform1i(uniform("source"), 0);
  gl.uniform1i(uniform("weights"), 1);

  const throwIfRejected = () => {
    const error = gl.getError();
    if (error !== gl.NO_ERROR && error !== gl.CONTEXT_LOST_WEBGL) {
      throw new Error(`WebGL error ${error}`);
    }
  };

  const createTexture = () => {
    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    return texture;
  };

  const createDirection = (x: number, y: number) => {
    const weights = createTexture();
    let filter = { taps: 1, reach: 1 };
    let current = "";
    return {
      update(source: number, span: Span) {
        const wanted = [source, span.total, span.from, span.count].join();
        if (wanted === current) return;
        const { rows, ...rest } = scalingWeights(source, span);
        gl.bindTexture(gl.TEXTURE_2D, weights);
        const width = rest.taps + 1;
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.R32F, width, span.count, 0, gl.RED, gl.FLOAT, rows);
        throwIfRejected();
        filter = rest;
        current = wanted;
      },
      draw(source: WebGLTexture, target: WebGLFramebuffer | null, width: number, height: number) {
        gl.bindFramebuffer(gl.FRAMEBUFFER, target);
        gl.viewport(0, 0, width, height);
        gl.activeTexture(gl.TEXTURE1);
        gl.bindTexture(gl.TEXTURE_2D, weights);
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, source);
        gl.uniform2i(along, x, y);
        gl.uniform1i(taps, filter.taps);
        gl.uniform1i(reach, filter.reach);
        gl.uniform1i(flippedHeight, target ? 0 : height);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
      },
    };
  };

  const across = createDirection(1, 0);
  const down = createDirection(0, 1);
  const picture = createTexture();
  const widened = createTexture();
  const framebuffer = gl.createFramebuffer();
  gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
  gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, widened, 0);
  let widenedSize = "";

  return {
    load(source: VideoFrame | HTMLVideoElement) {
      gl.bindTexture(gl.TEXTURE_2D, picture);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, source);
    },

    draw(width: number, height: number, columns: Span, rows: Span) {
      if (canvas.width !== columns.count) canvas.width = columns.count;
      if (canvas.height !== rows.count) canvas.height = rows.count;
      across.update(width, columns);
      down.update(height, rows);
      if (widenedSize !== `${columns.count}x${height}`) {
        const [format, type] = [gl.RGB10_A2, gl.UNSIGNED_INT_2_10_10_10_REV];
        gl.bindTexture(gl.TEXTURE_2D, widened);
        gl.texImage2D(gl.TEXTURE_2D, 0, format, columns.count, height, 0, gl.RGBA, type, null);
        throwIfRejected();
        widenedSize = `${columns.count}x${height}`;
      }
      across.draw(picture, framebuffer, columns.count, height);
      down.draw(widened, null, columns.count, rows.count);
    },

    async finish() {
      const end = performance.now() + maxWait;
      const drawn = gl.fenceSync(gl.SYNC_GPU_COMMANDS_COMPLETE, 0);
      const drawing = () =>
        drawn && gl.clientWaitSync(drawn, gl.SYNC_FLUSH_COMMANDS_BIT, 0) === gl.TIMEOUT_EXPIRED;
      while (drawing()) {
        // With a GPU that hangs, getError would block the page.
        if (performance.now() > end) return;
        await new Promise(done => setTimeout(done));
      }
      gl.deleteSync(drawn);
      // This covers the frame's upload too. Right after it, getError would block the page for
      // about 0.5 ms a frame instead of 0.1 ms.
      throwIfRejected();
    },

    release() {
      gl.getExtension("WEBGL_lose_context")?.loseContext();
    },
  };
}
