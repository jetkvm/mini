// How the camera data channel carries one JPEG (src/hooks/useHostMedia.ts).
// Run from frontend/jetkvm-ui with Node 22.21.1: node --test tests/host-camera-chunks.mjs
import assert from "node:assert/strict";
import { test } from "node:test";

import { chunkFrame } from "../src/hooks/useHostMedia.ts";

function frame(length) {
  return Uint8Array.from({ length }, (_, i) => (i * 7) & 0xff);
}

function reassemble(chunks) {
  return Uint8Array.from(chunks.flatMap(chunk => [...chunk.subarray(1)]));
}

for (const length of [1, 1099, 1100, 5000, 98304]) {
  test(`a ${length} byte frame arrives whole, with only its last chunk flagged`, () => {
    const jpeg = frame(length);
    const chunks = chunkFrame(jpeg);
    assert.deepEqual(reassemble(chunks), jpeg);
    assert.deepEqual(
      chunks.map(chunk => chunk[0]),
      chunks.map((_, i) => (i === chunks.length - 1 ? 0x01 : 0x00)),
    );
  });
}

test("an empty frame still ends the frame", () => {
  assert.deepEqual(chunkFrame(new Uint8Array(0)), [Uint8Array.of(0x01)]);
});
