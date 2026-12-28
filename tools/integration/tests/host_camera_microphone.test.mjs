import assert from 'node:assert/strict';
import { test } from 'node:test';
import { hostAgent } from '../lib/host.mjs';
import { connect, until } from '../lib/mini.mjs';
import { hostTestUsb } from '../lib/usb.mjs';
import { webrtcStats } from '../lib/video.mjs';

const INPUT_DEVICES = ['keyboard', 'absolute_mouse', 'relative_mouse'];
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

// A host adds the camera shortly after the input devices.
const hostCamera = host => until(() => host.post('/camera/try-format', MODES[0]), Boolean, 10);

// Keyboard, both mice, mass storage, microphone and camera, with OS Services:
// the USB controller's seven IN endpoints. A Linux host.
test('the host gets every USB device of the largest set', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  const all = { ...(await mini.rpc('getUsbDevices')), keyboard: true, absolute_mouse: true, relative_mouse: true,
    mass_storage: true, microphone: true, camera: true };

  await mini.rpc('setUsbDevices', { devices: all });
  assert.deepEqual(await mini.rpc('getUsbDevices'), all);
  await host.inputDevices(INPUT_DEVICES, 30);
  await until(() => mini.rpc('getCameraState'), state => state.active, 30);
  await until(() => mini.rpc('getMicrophoneState'), state => state.active, 30);
});

// A Linux host. No browser shares a camera, so the Mini sends its black
// picture, and again each second.
test('the host gets a picture from the Mini\'s camera in every mode, also while another program asks for a format', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  await mini.rpc('setUsbDevices', { devices: { ...(await mini.rpc('getUsbDevices')), camera: true } });
  await until(() => mini.rpc('getCameraState'), state => state.active, 30);
  await host.inputDevices(INPUT_DEVICES, 30);
  await hostCamera(host);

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
  await host.inputDevices(INPUT_DEVICES, 10);
});

// A Linux host. The frames take 3 x 96 KiB. An upload to the TF card needs that
// PSRAM when Tailscale is on too.
test('the camera has PSRAM for its frames only while the host reads it', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  await mini.rpc('setUsbDevices', { devices: { ...(await mini.rpc('getUsbDevices')), camera: true } });
  await until(() => mini.rpc('getCameraState'), state => state.active, 30);
  await host.inputDevices(INPUT_DEVICES, 30);
  await hostCamera(host);

  const capture = host.post('/camera/capture', { ...MODES[0], fps: 30, seconds: 4 });
  await until(() => mini.rpc('getCameraState'), state => state.streaming, 10);
  const { psramFree: beside } = await webrtcStats(mini);
  await capture;
  await until(() => webrtcStats(mini), stats => stats.psramFree - beside >= 256 * 1024, 10);
});

// A Linux host. No browser shares a microphone, so the host records silence.
test('the host records from the Mini\'s microphone', { timeout: 180_000 }, async t => {
  const bench = await setup(t);
  if (!bench) return;
  const { host, mini } = bench;
  await mini.rpc('setUsbDevices', { devices: { ...(await mini.rpc('getUsbDevices')), microphone: true } });
  await until(() => mini.rpc('getMicrophoneState'), state => state.active, 30);
  await host.inputDevices(INPUT_DEVICES, 30);

  const recording = host.post('/microphone/record', { seconds: 3 });
  await until(() => mini.rpc('getMicrophoneState'), state => state.hostListening, 10);
  const recorded = await recording;
  assert.equal(recorded.samples, 3 * recorded.rate, `the host got every sample: ${JSON.stringify(recorded)}`);
  assert.equal(recorded.peak, 0, `silence: ${JSON.stringify(recorded)}`);
  await until(() => mini.rpc('getMicrophoneState'), state => !state.hostListening, 10);
});
