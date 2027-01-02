import assert from 'node:assert/strict';
import { test } from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import { apiAccess, jpegSize } from '../lib/api.mjs';
import { hostAgent } from '../lib/host.mjs';
import { connect, until } from '../lib/mini.mjs';
import { hostTestUsb } from '../lib/usb.mjs';
import { hdmiCapture, webrtcStats } from '../lib/video.mjs';
import { VIEWERS, vncServer } from '../lib/vnc.mjs';

const KEYSYM_J = 0x6a;
const KEY_J = 36;
const BTN_RIGHT = 0x111;
const REL_WHEEL = 8;
const ABSOLUTE_MAX = 32767;
// The hardware encodes whole MCUs of a captured line.
const JPEG_WIDTH_ALIGN = 16;
// Of 255, for the mean of each colour. The scaler of a screenshot darkens a
// colour by up to 6. On a bright or a dark screen, limited range taken for full
// range differs by 16 or more.
const MEAN_TOLERANCE = 8;

async function meanColor(mini, picture, encoded) {
  if (!encoded) {
    const sums = [0, 0, 0];
    for (let at = 0; at < picture.length; at += 3) for (let i = 0; i < 3; i++) sums[i] += picture[at + 2 - i];
    return sums.map(sum => sum / (picture.length / 3));
  }
  return mini.page.evaluate(async base64 => {
    const binary = Uint8Array.from(atob(base64), character => character.charCodeAt(0));
    const bitmap = await createImageBitmap(new Blob([binary], { type: 'image/jpeg' }));
    const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
    const context = canvas.getContext('2d');
    context.drawImage(bitmap, 0, 0);
    const { data } = context.getImageData(0, 0, bitmap.width, bitmap.height);
    const sums = [0, 0, 0];
    for (let at = 0; at < data.length; at += 4) for (let i = 0; i < 3; i++) sums[i] += data[at + i];
    return sums.map(sum => sum / (data.length / 4));
  }, picture.toString('base64'));
}

test('each kind of VNC viewer gets the screen, in the colours of a screenshot', { timeout: 240_000 }, async t => {
  const mini = await connect();
  let server = null;
  let api = null;
  let viewer = null;
  t.after(async () => {
    try {
      await viewer?.close();
      await mini.open();
      await server?.restore();
      await api?.restore();
    } finally {
      await mini.close();
    }
  });
  await hdmiCapture(mini);
  server = await vncServer(mini);
  api = await apiAccess(mini);
  const token = await api.token('view');
  const { width, height } = await mini.rpc('getVideoState');
  await mini.leave();

  for (const [kind, encodings] of Object.entries(VIEWERS)) {
    viewer = await server.connect(encodings);
    let wiggle = 0;
    // The pointer moves, so a still screen has changes to send.
    const stats = await until(async () => {
      viewer.pointer(200 + (wiggle++ % 2) * 40, 200, 0);
      return viewer.stats();
    }, now => now.error !== null || now.updates >= 10, 40);
    assert.equal(stats.error, null, `${kind}: ${stats.error}`);
    const encoding = kind === 'jpeg' && width % JPEG_WIDTH_ALIGN !== 0 ? 'zrle' : kind;
    assert.equal(stats.encoding, encoding);
    assert.deepEqual([stats.width, stats.height], [width, height], `${kind}: the size of the screen`);
    if (kind === 'h264') {
      assert.equal(stats.resets, 1, 'the H.264 stream starts once');
    } else {
      await sleep(5000);
      const picture = viewer.picture();
      if (encoding === 'jpeg') assert.deepEqual(jpegSize(picture), { width, height });
      const shot = await token.screenshot();
      assert.equal(shot.status, 200, `a screenshot beside a ${kind} viewer`);
      const expected = await meanColor(mini, shot.bytes, true);
      const got = await meanColor(mini, picture, encoding === 'jpeg');
      t.diagnostic(`${kind}: mean colour ${got.map(Math.round)}, in a screenshot ${expected.map(Math.round)}`);
      got.forEach((mean, i) => assert.ok(Math.abs(mean - expected[i]) <= MEAN_TOLERANCE, `${kind}: mean colour ${got}, in a screenshot ${expected}`));
    }
    await viewer.close();
    await until(() => webrtcStats(mini), now => now.sessionActive === false, 10);
  }
});

test('a VNC viewer and the web UI end each other, and the keys and the mouse of a viewer reach the host', { timeout: 180_000 }, async t => {
  const host = await hostAgent(t);
  if (!host) return;
  const mini = await connect();
  let server = null;
  let restoreUsb = null;
  let viewer = null;
  t.after(async () => {
    try {
      await viewer?.close();
      await mini.open();
      await server?.restore();
      await restoreUsb?.();
    } finally {
      await mini.close();
    }
  });
  restoreUsb = await hostTestUsb(mini);
  await hdmiCapture(mini);
  server = await vncServer(mini);
  await host.inputDevices(['keyboard', 'absolute_mouse', 'relative_mouse'], 30);

  const browser = (await webrtcStats(mini)).generation;
  viewer = await server.connect(VIEWERS.h264, { decode: false });
  await until(() => webrtcStats(mini), now => now.sessionActive && now.generation !== browser, 10);
  // The host opens a new input device some time after it lists it.
  await until(async () => {
    await host.clear('/events/keyboard');
    viewer.key(KEYSYM_J, true);
    viewer.key(KEYSYM_J, false);
    return until(() => host.get('/events/keyboard'), events =>
      events.filter(event => event.code === KEY_J).map(event => event.type).join() === 'key_press,key_release', 3);
  }, () => true, 30);
  await until(async () => {
    await host.clear('/events/mouse');
    const { width, height } = viewer.stats();
    const position = [width, height].map(size => Math.floor(100 * ABSOLUTE_MAX / (size - 1)));
    viewer.pointer(150, 150, 0);
    viewer.pointer(100, 100, 4);
    viewer.pointer(100, 100, 0);
    viewer.pointer(100, 100, 0x10);
    viewer.pointer(100, 100, 0);
    return until(() => host.get('/events/mouse'), events =>
      events.filter(event => event.type === 'mouse_button' && event.code === BTN_RIGHT).map(event => event.value).join() === '1,0' &&
      events.filter(event => event.type === 'mouse_move_abs').map(event => [event.x, event.y]).at(-1)?.join() === position.join() &&
      events.some(event => event.type === 'mouse_move_rel' && event.code === REL_WHEEL && event.value < 0), 3);
  }, () => true, 30);

  await mini.open();
  await until(async () => viewer.stats(), now => now.connected === false, 10);
  await until(mini.frames, count => count > 0, 30);
  await assert.rejects(server.connect(VIEWERS.jpeg, { password: 'wrong' }), /Wrong password/);
  const before = await mini.frames();
  await until(mini.frames, count => count > before, 15);

  viewer = await server.connect(VIEWERS.jpeg);
  await mini.open();
  await mini.rpc('setVNCEnabled', { enabled: false });
  await assert.rejects(server.connect(VIEWERS.jpeg));
});
