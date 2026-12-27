import assert from 'node:assert/strict';
import { test } from 'node:test';
import { restoreSettings } from './mini.mjs';

function build(state, knownFields) {
  const known = settings => Object.fromEntries(Object.entries(settings).filter(([field]) => knownFields.includes(field)));
  const writes = [];
  return {
    writes,
    network: {
      read: async () => ({ ...state }),
      store: async (rpc, settings) => {
        if (Object.keys(known(settings)).length !== Object.keys(settings).length) throw new Error('Invalid network settings');
        writes.push(settings);
        Object.assign(state, settings);
      },
    },
  };
}

test('a field that the installed build added does not count as a difference', async () => {
  const { network, writes } = build({ hostname: 'a', ports: '1-2' }, ['hostname', 'ports']);
  await restoreSettings(null, { network: { hostname: 'a' } }, { network });
  assert.deepEqual(writes, []);
});

test('a changed field is stored again on a build with other fields', async () => {
  const added = build({ hostname: 'b', ports: '1-2' }, ['hostname', 'ports']);
  await restoreSettings(null, { network: { hostname: 'a' } }, { network: added.network });
  assert.deepEqual(added.writes, [{ hostname: 'a' }]);
  const removed = build({ hostname: 'b' }, ['hostname']);
  await restoreSettings(null, { network: { hostname: 'a', ports: '1-2' } }, { network: removed.network });
  assert.deepEqual(removed.writes, [{ hostname: 'a' }]);
});

test('a field that both builds have must read back as it was found', async () => {
  const network = { read: async () => ({ hostname: 'b' }), store: async () => undefined };
  await assert.rejects(restoreSettings(null, { network: { hostname: 'a' } }, { network }), /did not store network/);
});
