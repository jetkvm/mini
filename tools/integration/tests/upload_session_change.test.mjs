import assert from 'node:assert/strict';
import http from 'node:http';
import { test } from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import { seededBytes } from '../../combined_load/runner/content.mjs';
import { connect, until } from '../lib/mini.mjs';

const MIB = 1024 * 1024;
// More than the card can write during the session changes.
const SIZE = 512 * MIB;
const CHANGES = 12;
// A refused session tries again after 12 s or more.
const SESSION_MS = 10_000;
const RUNNING_BYTES = 8 * MIB;

// Sends the upload's body as fast as the Mini takes it, so that lwIP's
// receive queue has bytes in it, until stop().
function upload(mini, uploadId) {
  const block = seededBytes(1, MIB);
  const state = { sent: 0, answer: null, error: null };
  let stopped = false;
  const request = http.request(new URL(`/storage/upload?uploadId=${encodeURIComponent(uploadId)}`, mini.url),
    { method: 'POST', headers: { 'Content-Type': 'application/octet-stream', 'Content-Length': SIZE } });
  request.on('response', response => {
    state.answer = response.statusCode;
    response.resume();
  });
  request.on('error', error => {
    if (!stopped) state.error = error.message;
  });
  const more = () => {
    while (!stopped && !state.error && state.sent < SIZE) {
      state.sent += block.length;
      if (!request.write(block)) {
        request.once('drain', more);
        return;
      }
    }
  };
  more();
  return {
    state,
    stop: () => {
      stopped = true;
      request.destroy();
    },
  };
}

test('a browser session opens at once while a file uploads to the TF card', { timeout: 300_000 }, async t => {
  const mini = await connect();
  if (!mini.url.startsWith('http:')) {
    await mini.close();
    t.skip('the test uploads over plain HTTP');
    return;
  }
  const stats = async () => (await fetch(new URL('/webrtc/stats', mini.url), { signal: AbortSignal.timeout(10_000) })).json();
  // The memory count per task of a bench build takes 0.40 MB of PSRAM, which
  // leaves about 0 B for a session beside an upload.
  if ((await stats()).memoryOwners) {
    await mini.close();
    t.skip('the test needs a build without the memory count (build.mjs --memory-owners-off)');
    return;
  }
  const filename = `integration-upload-session-${Date.now()}.img`;
  let running = null;
  let other = null;
  t.after(async () => {
    try {
      running?.stop();
      await other?.close().catch(() => undefined);
      await mini.open();
      await until(async () => {
        const left = (await mini.rpc('listStorageFiles')).files.filter(file => file.filename.startsWith(filename));
        for (const file of left) await mini.rpc('deleteStorageFile', { filename: file.filename });
        return left;
      }, left => left.length === 0, 60);
    } finally {
      await mini.close();
    }
  });

  const { dataChannel: uploadId } = await mini.rpc('startStorageFileUpload', { filename, size: SIZE });
  running = upload(mini, uploadId);
  await until(() => running.state.sent, sent => sent > RUNNING_BYTES, 30);
  const before = await stats();
  let lowest = before.psramFree;

  const times = [];
  for (let change = 0; change < CHANGES; ++change) {
    const from = Date.now();
    if (change % 2 === 0) {
      other = await mini.session();
    } else {
      await mini.open();
      await other.close();
      other = null;
    }
    times.push(Date.now() - from);
    lowest = Math.min(lowest, (await stats()).psramFree);
    await sleep(500);
  }
  const after = await stats();
  const { answer, error, sent } = running.state;
  t.diagnostic(`sessions opened after ${times.join(', ')} ms; ${Math.round(sent / MIB)} MiB sent; ` +
    `lowest free PSRAM read ${lowest} B, since the start ${after.psramMinimum} B`);
  assert.deepEqual({ answer, error }, { answer: null, error: null }, 'the upload ran during all session changes');
  assert.equal(after.memoryBudget.admissionDenials, before.memoryBudget.admissionDenials, 'the Mini refused no memory request');
  assert.ok(Math.max(...times) <= SESSION_MS, `a session opened after ${Math.max(...times)} ms`);
  assert.ok(after.psramMinimum >= after.memoryBudget.psramHardFloor, 'free PSRAM stayed over the hard floor');
});
