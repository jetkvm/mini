// The input device types that host.mjs's inputDevices() waits for, against
// /input/devices lists of the remote agent on the rigs' Linux hosts.
// tools/run_all_tests.sh runs this file; it needs no Mini.
import assert from 'node:assert/strict';
import { test } from 'node:test';
import { expectedInputTypes, jetkvmInputTypes } from './input_devices.mjs';

const NOT_JETKVM = [
  { name: 'AT Translated Set 2 keyboard', handler: 'event0', path: '/dev/input/event0', type: 'keyboard', phys: 'isa0060/serio0/input0', is_jetkvm: false },
  { name: 'ImExPS/2 Generic Explorer Mouse', handler: 'event2', path: '/dev/input/event2', type: 'relative_mouse', phys: 'isa0060/serio1/input0', is_jetkvm: false },
  { name: 'QEMU QEMU USB Tablet', handler: 'event3', path: '/dev/input/event3', type: 'absolute_mouse', phys: 'usb-0000:00:1d.7-1/input0', is_jetkvm: false },
];
const KEYBOARD = { name: 'JetKVM USB Emulation Device', handler: 'event4', path: '/dev/input/event4', type: 'keyboard', phys: 'usb-0000:07:1b.0-1/input0', is_jetkvm: true };
const ABSOLUTE = { name: 'JetKVM USB Emulation Device Mouse', handler: 'event5', path: '/dev/input/event5', type: 'absolute_mouse', phys: 'usb-0000:07:1b.0-1/input1', is_jetkvm: true };
const ABSOLUTE_RELATIVE = { name: 'JetKVM USB Emulation Device', handler: 'event10', path: '/dev/input/event10', type: 'relative_mouse', phys: 'usb-0000:07:1b.0-1/input1', is_jetkvm: true };

const RELATIVE = { name: 'JetKVM USB Emulation Device', handler: 'event5', path: '/dev/input/event5', type: 'relative_mouse', phys: 'usb-0000:07:1b.0-1/input1', is_jetkvm: true };

const NVIDIA_ABSOLUTE = [...NOT_JETKVM, KEYBOARD, ABSOLUTE, ABSOLUTE_RELATIVE];
const NVIDIA_RELATIVE = [...NOT_JETKVM, KEYBOARD, RELATIVE];
const NVIDIA_KEYBOARD = [...NOT_JETKVM, KEYBOARD];
const N100_ABSOLUTE = [
  { name: 'JetKVM USB Emulation Device', handler: 'event3', path: '/dev/input/event3', type: 'keyboard', phys: 'usb-0000:00:14.0-4/input0', is_jetkvm: true },
  { name: 'JetKVM USB Emulation Device Mouse', handler: 'event4', path: '/dev/input/event4', type: 'absolute_mouse', phys: 'usb-0000:00:14.0-4/input1', is_jetkvm: true },
  { name: 'JetKVM USB Emulation Device', handler: 'event5', path: '/dev/input/event5', type: 'relative_mouse', phys: 'usb-0000:00:14.0-4/input1', is_jetkvm: true },
];

const matches = (devices, functions) => assert.deepEqual(jetkvmInputTypes(devices), expectedInputTypes(functions));
const differs = (devices, functions) => assert.notDeepEqual(jetkvmInputTypes(devices), expectedInputTypes(functions));

test('the keyboard and the absolute mouse match the host\'s three input devices', () => {
  matches(NVIDIA_ABSOLUTE, ['keyboard', 'absolute_mouse']);
  matches(N100_ABSOLUTE, ['keyboard', 'absolute_mouse']);
  differs(NVIDIA_ABSOLUTE, ['keyboard', 'relative_mouse']);
});

test('the keyboard and the relative mouse match the host\'s two input devices', () => {
  matches(NVIDIA_RELATIVE, ['keyboard', 'relative_mouse']);
  differs(NVIDIA_RELATIVE, ['keyboard', 'absolute_mouse']);
});

test('the keyboard alone, and USB off, match the host\'s lists', () => {
  matches(NVIDIA_KEYBOARD, ['keyboard']);
  matches(NOT_JETKVM, []);
});

test('the match does not depend on phys', () => {
  matches(NVIDIA_ABSOLUTE.map(device => ({ ...device, phys: null })), ['keyboard', 'absolute_mouse']);
});

test('a missing or extra input device of the Mini does not match', () => {
  differs(NVIDIA_ABSOLUTE.filter(device => device !== ABSOLUTE), ['keyboard', 'absolute_mouse']);
  differs(NVIDIA_ABSOLUTE.filter(device => device !== ABSOLUTE_RELATIVE), ['keyboard', 'absolute_mouse']);
  differs(NVIDIA_ABSOLUTE.filter(device => device !== KEYBOARD), ['keyboard', 'absolute_mouse']);
  differs([...NVIDIA_ABSOLUTE, { ...ABSOLUTE_RELATIVE, handler: 'event11', phys: 'usb-0000:07:1b.0-1/input2' }], ['keyboard', 'absolute_mouse']);
});
