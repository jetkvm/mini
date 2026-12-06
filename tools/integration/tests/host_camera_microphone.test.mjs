import assert from 'node:assert/strict';
import { test } from 'node:test';
import { hostAgent } from '../lib/host.mjs';
import { connect, until } from '../lib/mini.mjs';
import { hostTestUsb } from '../lib/usb.mjs';

const MODES = [
  { width: 1280, height: 720 },
  { width: 640, height: 480 },
  { width: 640, height: 360 },
];

async function setup(t) {
  const host = await hostAgent(t);
  if (!host) return null;
  const mini = await connect();
  let restoreUsb = null;
  t.after(async () => {
    try {
      await restoreUsb?.();
    } finally {
      await mini.close();
    }
  });
  restoreUsb = await hostTestUsb(mini);
  return { host, mini };
}

// The USB controller has an IN endpoint for five of keyboard, the two mice,
// mass storage, microphone and camera.
test('the Mini refuses a set of USB devices that the USB controller cannot operate, and names the ways out', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  const found = await mini.rpc('getUsbDevices');
  const all = { ...found, microphone: true, camera: true };

  await assert.rejects(mini.rpc('setUsbDevices', { devices: all }), /cannot operate this combination of USB devices/);
  assert.deepEqual(await mini.rpc('getUsbDevices'), found, 'a refused set changes nothing');

  const check = await mini.rpc('checkUsbDevices', { devices: all, keep: ['camera', 'microphone'] });
  assert.equal(check.fits, false);
  assert.ok(check.fixes.length > 0, 'the Mini names at least one way out');
  for (const fix of check.fixes) {
    assert.ok(fix.every(change => change.enabled === false && !['camera', 'microphone'].includes(change.device)),
      `a fix turns off only devices that the user did not ask to keep: ${JSON.stringify(fix)}`);
    const fixed = { ...all, ...Object.fromEntries(fix.map(change => [change.device, change.enabled])) };
    assert.equal((await mini.rpc('checkUsbDevices', { devices: fixed })).fits, true, `the set fits after ${JSON.stringify(fix)}`);
  }

  await mini.rpc('setUsbDevices', { devices: { ...all, relative_mouse: false } });
  await host.inputDevices(['keyboard', 'absolute_mouse'], 30);
  await until(() => mini.rpc('getCameraState'), state => state.active, 30);
  await until(() => mini.rpc('getMicrophoneState'), state => state.active, 30);
});

// A Linux host. No browser shares a camera, so the Mini sends its black
// picture, and again each second.
test('the host gets a picture from the Mini\'s camera in every mode, also while another program asks for a format', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  await mini.rpc('setUsbDevices', { devices: { ...(await mini.rpc('getUsbDevices')), relative_mouse: false, camera: true } });
  await until(() => mini.rpc('getCameraState'), state => state.active, 30);
  await host.inputDevices(['keyboard', 'absolute_mouse'], 30);

  for (const mode of MODES) {
    // A program that lists the camera's formats (PipeWire does) asks the
    // device also while another program has the stream.
    const capture = host.post('/camera/capture', { ...mode, fps: 30, seconds: 4 });
    await until(() => mini.rpc('getCameraState'), state => state.streaming, 10);
    const other = MODES[(MODES.indexOf(mode) + 1) % MODES.length];
    assert.deepEqual(await host.post('/camera/try-format', other), other);
    const captured = await capture;
    const detail = `${mode.width}x${mode.height}: ${JSON.stringify(captured)}`;
    assert.ok(captured.frames >= 3, `a picture at once and one each second: ${detail}`);
    // The first frame of the first stream after the USB devices connect can
    // lack its start: about 1 stream in 24 on the N100 bench.
    const firstLacksStart = captured.invalid_frames?.[0]?.startsWith('frame 0:') ? 1 : 0;
    assert.equal(captured.invalid - firstLacksStart, 0, detail);
    assert.equal(captured.wrong_size, 0, detail);
    assert.ok(Math.max(captured.mean.r, captured.mean.g, captured.mean.b) < 16, `the picture is black: ${detail}`);
  }
  await until(() => mini.rpc('getCameraState'), state => !state.streaming, 1);
  await host.inputDevices(['keyboard', 'absolute_mouse'], 10);
});

// A Linux host. No browser shares a microphone, so the host records silence.
test('the host records from the Mini\'s microphone', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  await mini.rpc('setUsbDevices', { devices: { ...(await mini.rpc('getUsbDevices')), relative_mouse: false, microphone: true } });
  await until(() => mini.rpc('getMicrophoneState'), state => state.active, 30);
  await host.inputDevices(['keyboard', 'absolute_mouse'], 30);

  const recording = host.post('/microphone/record', { seconds: 3 });
  await until(() => mini.rpc('getMicrophoneState'), state => state.hostListening, 10);
  const recorded = await recording;
  assert.equal(recorded.samples, 3 * recorded.rate, `the host got every sample: ${JSON.stringify(recorded)}`);
  assert.equal(recorded.peak, 0, `silence: ${JSON.stringify(recorded)}`);
  await until(() => mini.rpc('getMicrophoneState'), state => !state.hostListening, 10);
});
