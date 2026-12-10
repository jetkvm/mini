import assert from 'node:assert/strict';
import { test } from 'node:test';
import { connect } from '../lib/mini.mjs';

// The Mini stores up to 25 macros of up to 10 steps with up to 6 keys each:
// one keyboard report has 6 keys.
const MAX_MACROS = 25;
const MAX_STEPS = 10;
const MAX_KEYS = 6;
// The six longest key names of the page's keyboard, and every modifier.
const LONGEST_KEY_NAMES = [
  'NumpadMemorySubtract', 'NumpadMemoryMultiply', 'ThousandsSeparator', 'NumpadMemoryRecall', 'NumpadMemoryDivide',
  'NumpadMemoryStore',
];
const MODIFIERS = ['ControlLeft', 'ControlRight', 'ShiftLeft', 'ShiftRight', 'AltLeft', 'AltRight', 'MetaLeft', 'MetaRight'];

// A list at every limit: ids of 31 bytes, and names of 50 characters, 47 of
// which take three bytes each in UTF-8.
const fullList = marker => Array.from({ length: MAX_MACROS }, (_, index) => {
  const number = String(index).padStart(2, '0');
  const prefix = `integration-lim-${marker}-${number}-`;
  return {
    id: prefix.padEnd(31, 'x'),
    name: '界'.repeat(47) + number + marker.toUpperCase(),
    sortOrder: index,
    steps: Array.from({ length: MAX_STEPS }, () => ({ keys: [...LONGEST_KEY_NAMES], modifiers: [...MODIFIERS], delay: 2000 })),
  };
});

// connect() records the Mini's macros, and close() stores them again. The Mini
// keeps a step of more than 6 keys from an older release only while that step
// stays stored, so close() could not store such a step again.
test('25 macros of 10 steps with 6 keys come back as stored, and a second full list replaces the first', { timeout: 120_000 }, async t => {
  const mini = await connect();
  t.after(() => mini.close());
  const stored = await mini.rpc('getKeyboardMacros');
  if (stored.some(macro => macro.steps.some(step => step.keys.length > MAX_KEYS))) {
    t.skip(`the Mini stores a macro step of more than ${MAX_KEYS} keys, which the test could not store again`);
    return;
  }
  const startedAt = Date.now();
  for (const marker of ['a', 'b']) {
    const macros = fullList(marker);
    await mini.rpc('setKeyboardMacros', { params: { macros } });
    assert.deepEqual(await mini.rpc('getKeyboardMacros'), macros, `list ${marker} comes back as stored`);
  }
  assert.ok(Date.now() - startedAt <= 60_000, 'the test takes 60 seconds at most');
});
