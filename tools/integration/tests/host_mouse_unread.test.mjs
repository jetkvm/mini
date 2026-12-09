import assert from 'node:assert/strict';
import { test } from 'node:test';
import { hostAgent } from '../lib/host.mjs';
import { keyboard } from '../lib/keys.mjs';
import { connect, until } from '../lib/mini.mjs';
import { hostTestUsb } from '../lib/usb.mjs';

const INPUT_DEVICES = ['keyboard', 'absolute_mouse'];
const HID_SPACE = 0x2c;
const KEY_SPACE = 57;
const EDGE = 32767;
const KEYS = 5;
const MAX_KEY_MS = 250;

// The host's names of the Mini's HID interfaces that are no keyboard, for
// example "1-2:1.1": HID class (03) without the boot keyboard protocol (01),
// on a device whose manufacturer is JetKVM.
const OTHER_HID_INTERFACES =
  'for d in /sys/bus/usb/devices/*-*/; do ' +
  '[ -f "$d/manufacturer" ] || continue; ' +
  'grep -qi jetkvm "$d/manufacturer" 2>/dev/null || continue; ' +
  'for i in "$d"*:*/; do ' +
  '[ -f "$i/bInterfaceClass" ] || continue; ' +
  '[ "$(cat "$i/bInterfaceClass")" = "03" ] || continue; ' +
  '[ "$(cat "$i/bInterfaceProtocol")" != "01" ] && basename "$i"; ' +
  'done; ' +
  'done';

// Runs in the page. Sends a pointer move every 8 ms, as a hand on the mouse
// does. After 2 seconds of moves it presses `key` `count` times and takes the
// time from each press to the Mini's key-state report (0x33) that has the key
// down, which the Mini sends when the host's port has taken the key.
async function keyTimesDuringMoves([key, count, timeoutMs]) {
  const channel = window.__integrationChannels.hidrpc;
  const keys = window.__integrationKeys;
  const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
  let step = 0;
  const moves = setInterval(() => keys.pointer(1000 + (step++ % 500) * 60, 16384, 0), 8);
  const down = () => new Promise(resolve => {
    const startedAt = performance.now();
    const timer = setTimeout(() => finish(null), timeoutMs);
    const onMessage = event => {
      const bytes = new Uint8Array(event.data);
      if (bytes[0] === 0x33 && bytes.slice(2).includes(key)) finish(performance.now() - startedAt);
    };
    function finish(ms) {
      clearTimeout(timer);
      channel.removeEventListener('message', onMessage);
      resolve(ms);
    }
    channel.addEventListener('message', onMessage);
    keys.press(key, true);
  });
  try {
    await sleep(2000);
    const times = [];
    for (let i = 0; i < count; i++) {
      times.push(await down());
      keys.press(key, false);
      await sleep(500);
    }
    return times;
  } finally {
    clearInterval(moves);
  }
}

// A Linux text console has no program that opens the mouse, so the host
// never takes the Mini's mouse reports. The test gets the same state with the
// host's HID driver unbound from the Mini's mouse. Linux host.
test('a key reaches the host at once while the host does not read the moving mouse', { timeout: 300_000 }, async t => {
  const host = await hostAgent(t);
  if (!host) return;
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
  await host.inputDevices(INPUT_DEVICES, 30);
  const keys = await keyboard(mini);

  const interfaces = (await host.exec(OTHER_HID_INTERFACES)).trim().split('\n').filter(Boolean);
  assert.ok(interfaces.length > 0, 'the host has the USB interface of the Mini\'s mouse');
  for (const name of interfaces) assert.match(name, /^[\d.-]+:\d+\.\d+$/, 'a USB interface name');
  // The driver's files take a write of root alone.
  const driver = (file, quiet) => interfaces.map(name =>
    `echo -n "${name}" | sudo -n tee /sys/bus/usb/drivers/usbhid/${file} > /dev/null${quiet ? ' 2>&1 || true' : ''}`).join('; ');

  try {
    await host.exec(driver('unbind', false), 10_000);
    await host.clear('/events/keyboard');
    const times = await mini.page.evaluate(keyTimesDuringMoves, [HID_SPACE, KEYS, 20_000]);
    t.diagnostic(`time from a key press to its key-state report, in ms: ${times.map(ms => ms === null ? 'none' : Math.round(ms)).join(', ')}`);
    for (const ms of times) {
      assert.ok(ms !== null, 'the Mini reports each key within 20 seconds');
      assert.ok(ms <= MAX_KEY_MS, `a key takes ${MAX_KEY_MS} ms at most, and one took ${Math.round(ms)} ms`);
    }
    const presses = await until(
      async () => (await host.get('/events/keyboard')).filter(event => event.code === KEY_SPACE && event.type === 'key_press'),
      events => events.length >= KEYS, 10).catch(() => []);
    assert.equal(presses.length, KEYS, 'the host gets each key press');
  } finally {
    await host.exec(driver('bind', true), 10_000);
  }

  // With a reader again, the mouse works as before.
  await host.inputDevices(INPUT_DEVICES, 30);
  const moves = await until(async () => {
    await host.clear('/events/mouse');
    await keys.pointer(0, 0, 0);
    await keys.pointer(EDGE, EDGE, 0);
    return until(async () => (await host.get('/events/mouse')).filter(event => event.type === 'mouse_move_abs'),
      found => found.length > 0, 1).catch(() => []);
  }, found => found.length > 0, 30).catch(() => []);
  assert.ok(moves.length > 0, 'the host gets a pointer move after its driver has the mouse again');
});
