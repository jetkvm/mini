import assert from 'node:assert/strict';
import net from 'node:net';
import { test } from 'node:test';
import { seededBytes, sha256 } from '../../combined_load/runner/content.mjs';
import { connect } from '../lib/mini.mjs';

const KIB = 1024;
// The upload's PSRAM request besides its TCP window: the writer task's stack.
const WRITER_STACK = 6144;
// PSRAM per byte that waits in lwIP's receive queue (frame headers, heap
// blocks, the pbuf around each frame), measured on an Ethernet Mini.
const QUEUED_FOOTPRINT = 1.1;
// lwIP queues at most 256 frames of a connection that is not read
// (CONFIG_LWIP_TCP_RECVMBOX_SIZE), and the HTTP server's listen backlog has
// room for 5 connections that it has not accepted: 4 of these and one more.
const HELD_BYTES_MAX = 336 * KIB;
const HELD_CONNECTIONS = 4;
// The server closes a connection whose request head takes longer than 5 s.
const STALL_MS = 1500;
const ACCEPT_MS = 300;
const STEADY_MS = 2000;
const STEADY_BYTES = 16 * KIB;

const wait = ms => new Promise(resolve => setTimeout(resolve, ms));

function open({ hostname, port }) {
  return new Promise((resolve, reject) => {
    const socket = net.connect(Number(port) || 80, hostname, () => resolve(socket));
    socket.once('error', reject);
  });
}

function response(socket) {
  return new Promise((resolve, reject) => {
    let text = '';
    socket.on('data', chunk => {
      text += chunk;
      const head = text.indexOf('\r\n\r\n');
      const length = /content-length: *(\d+)/i.exec(text)?.[1];
      if (head >= 0 && length !== undefined && text.length >= head + 4 + Number(length)) {
        socket.destroy();
        resolve({ status: Number(/^HTTP\/1\.1 (\d+)/.exec(text)?.[1]), body: text.slice(head + 4) });
      }
    });
    socket.on('error', reject);
    socket.on('close', () => reject(new Error(`the connection closed after ${JSON.stringify(text.slice(0, 80))}`)));
  });
}

// The stats once free PSRAM has changed by less than STEADY_BYTES in
// STEADY_MS: the margin that the test builds must hold until the admission.
async function steadyStats(mini) {
  const read = async () => (await fetch(new URL('/webrtc/stats', mini.url), { signal: AbortSignal.timeout(10_000) })).json();
  let last = await read();
  for (const end = Date.now() + 60_000; Date.now() < end;) {
    await wait(STEADY_MS);
    const now = await read();
    if (Math.abs(now.psramFree - last.psramFree) < STEADY_BYTES) return now;
    last = now;
  }
  throw new Error('free PSRAM did not hold still for 60 s');
}

// POSTs `data` for the upload while the HTTP server task waits for the rest
// of another request's head, so that the whole body is queued in lwIP when
// the server reads the upload's head. Connections that the server has not
// accepted yet hold more queued bytes, so that free PSRAM less the upload's
// request is `margin` at that moment. With `lasting`, a second request without
// the end of its head is the first of them, so that the server does not read
// and close the others while the upload repeats its memory check.
async function uploadQueued(t, mini, { filename, margin, data, lasting = false }) {
  const address = new URL(mini.url);
  if (address.protocol !== 'http:') {
    t.skip('the test sends its requests over plain sockets and needs the HTTP address of the Mini');
    return null;
  }
  const { dataChannel: uploadId } = await mini.rpc('startStorageFileUpload', { filename, size: data.length, sha256: sha256(data) });
  const stats = await steadyStats(mini);
  const budget = stats.memoryBudget;
  const window = budget.httpTcpReceiveMaximumBytes;
  const found = stats.psramFree - budget.psramAdmissionFloor - budget.reservedPsramBytes - window - WRITER_STACK;
  const held = Math.round((found - margin) / QUEUED_FOOTPRINT);
  const perConnection = Math.min(HELD_BYTES_MAX, window);
  t.diagnostic(`free PSRAM ${stats.psramFree} B, ${found} B over the upload's admission point; ${held} B held in other connections`);
  if (data.length > perConnection || held < 0 || held > HELD_CONNECTIONS * perConnection) {
    t.skip(`the Mini cannot be brought to ${margin} B over the upload's admission point with ${HELD_CONNECTIONS} connections of ${perConnection} B`);
    return null;
  }
  const others = [];
  const upload = await open(address);
  let stall;
  try {
    await wait(ACCEPT_MS);
    stall = await open(address);
    return await stallAndUpload(address, upload, stall, others, { uploadId, held, perConnection, data, lasting });
  } finally {
    upload.destroy();
    stall?.destroy();
    for (const socket of others) socket.resetAndDestroy();
  }
}

async function stallAndUpload(address, upload, stall, others, { uploadId, held, perConnection, data, lasting }) {
  const { host } = address;
  const openHead = `GET /device/status HTTP/1.1\r\nHost: ${host}\r\n`;
  const stalled = response(stall);
  stall.write(openHead);
  await wait(ACCEPT_MS);
  const answer = response(upload);
  upload.write(Buffer.concat([Buffer.from(`POST /storage/upload?uploadId=${encodeURIComponent(uploadId)} HTTP/1.1\r\n` +
    `Host: ${host}\r\nContent-Type: application/octet-stream\r\nContent-Length: ${data.length}\r\n\r\n`), data]));
  if (lasting) {
    const socket = await open(address);
    socket.on('error', () => undefined);
    socket.write(openHead);
    others.push(socket);
  }
  const count = Math.ceil(held / perConnection);
  for (let i = 0; i < count; ++i) {
    const socket = await open(address);
    socket.on('error', () => undefined);
    socket.write(Buffer.alloc(Math.ceil(held / count), 0x78));
    others.push(socket);
  }
  await wait(STALL_MS);
  stall.write('\r\n');
  assert.equal((await stalled).status, 200, 'the request that held the server is answered');
  return answer;
}

async function bench(t) {
  const mini = await connect();
  const filename = `integration-upload-queued-${Date.now()}.img`;
  t.after(async () => {
    try {
      for (const name of [filename, `${filename}.incomplete`]) {
        await mini.rpc('deleteStorageFile', { filename: name }).catch(e => {
          if (!/file does not exist/.test(e.message)) throw e;
        });
      }
    } finally {
      await mini.close();
    }
  });
  return { mini, filename };
}

test('an upload whose body reached the Mini before its head was read is admitted when it fits', { timeout: 120_000 }, async t => {
  const { mini, filename } = await bench(t);
  const data = seededBytes(1, 256 * KIB);
  const result = await uploadQueued(t, mini, { filename, margin: 128 * KIB, data });
  if (!result) return;
  assert.equal(result.status, 200, `the upload: ${result.body}`);
  const file = (await mini.rpc('listStorageFiles')).files.find(found => found.filename === filename);
  assert.equal(file?.size, data.length, 'the card has the whole file');
});

test('an upload that would take free PSRAM under the admission floor is refused', { timeout: 120_000 }, async t => {
  const { mini, filename } = await bench(t);
  const result = await uploadQueued(t, mini, { filename, margin: -128 * KIB, data: seededBytes(2, 64 * KIB), lasting: true });
  if (!result) return;
  assert.equal(result.status, 503);
  assert.match(result.body, /Insufficient memory headroom/);
});
