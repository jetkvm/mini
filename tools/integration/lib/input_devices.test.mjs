// The input device types that host.mjs's inputDevices() waits for, against
// /input/devices lists of the remote agent on the rigs' Linux hosts.
// tools/run_all_tests.sh runs this file; it needs no Mini.
import assert from 'node:assert/strict';
import { test } from 'node:test';
import { expectedInputTypes, jetkvmInputTypes } from './input_devices.mjs';

const NOT_JETKVM = [
  { name: 'AT Translated Set 2 keyboard', handler: 'event0', path: '/dev/input/event0', type: 'keyboard', is_jetkvm: false },
  { name: 'ImExPS/2 Generic Explorer Mouse', handler: 'event2', path: '/dev/input/event2', type: 'relative_mouse', is_jetkvm: false },
  { name: 'QEMU QEMU USB Tablet', handler: 'event3', path: '/dev/input/event3', type: 'absolute_mouse', is_jetkvm: false },
];
const KEYBOARD = { name: 'JetKVM USB Emulation Device', handler: 'event4', path: '/dev/input/event4', type: 'keyboard', is_jetkvm: true };
const ABSOLUTE = { name: 'JetKVM USB Emulation Device Mouse', handler: 'event5', path: '/dev/input/event5', type: 'absolute_mouse', is_jetkvm: true };
const RELATIVE = { name: 'JetKVM USB Emulation Device', handler: 'event6', path: '/dev/input/event6', type: 'relative_mouse', is_jetkvm: true };

const BOTH_MICE = [...NOT_JETKVM, KEYBOARD, ABSOLUTE, RELATIVE];

const matches = (devices, functions) => assert.deepEqual(jetkvmInputTypes(devices), expectedInputTypes(functions));
const differs = (devices, functions) => assert.notDeepEqual(jetkvmInputTypes(devices), expectedInputTypes(functions));

test('the keyboard and both mice match the host\'s three input devices', () => {
  matches(BOTH_MICE, ['keyboard', 'absolute_mouse', 'relative_mouse']);
  differs(BOTH_MICE, ['keyboard', 'absolute_mouse']);
  differs(BOTH_MICE, ['keyboard', 'relative_mouse']);
});

test('each mouse alone matches one input device of its type', () => {
  matches([...NOT_JETKVM, KEYBOARD, ABSOLUTE], ['keyboard', 'absolute_mouse']);
  matches([...NOT_JETKVM, KEYBOARD, RELATIVE], ['keyboard', 'relative_mouse']);
  differs([...NOT_JETKVM, KEYBOARD, RELATIVE], ['keyboard', 'absolute_mouse']);
});

test('the keyboard alone, and USB off, match the host\'s lists', () => {
  matches([...NOT_JETKVM, KEYBOARD], ['keyboard']);
  matches(NOT_JETKVM, []);
});

test('a missing or extra input device of the Mini does not match', () => {
  const all = ['keyboard', 'absolute_mouse', 'relative_mouse'];
  for (const missing of [KEYBOARD, ABSOLUTE, RELATIVE]) differs(BOTH_MICE.filter(device => device !== missing), all);
  differs([...BOTH_MICE, { ...RELATIVE, handler: 'event7' }], all);
});
