import assert from 'node:assert/strict';
import { test } from 'node:test';
import { restoreSettings, SETTINGS } from './mini.mjs';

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
  await restoreSettings(null, { network: { hostname: 'a' } }, { sameBuild: false, settings: { network } });
  assert.deepEqual(writes, []);
});

test('a changed field is stored again on a build with other fields', async () => {
  const added = build({ hostname: 'b', ports: '1-2' }, ['hostname', 'ports']);
  await restoreSettings(null, { network: { hostname: 'a' } }, { sameBuild: false, settings: { network: added.network } });
  assert.deepEqual(added.writes, [{ hostname: 'a' }]);
  const removed = build({ hostname: 'b' }, ['hostname']);
  await restoreSettings(null, { network: { hostname: 'a', ports: '1-2' } }, { sameBuild: false, settings: { network: removed.network } });
  assert.deepEqual(removed.writes, [{ hostname: 'a' }]);
});

test('a field that both builds have must read back as it was found', async () => {
  const network = { read: async () => ({ hostname: 'b' }), store: async () => undefined };
  await assert.rejects(restoreSettings(null, { network: { hostname: 'a' } }, { sameBuild: false, settings: { network } }), /did not store network/);
});

test('on the same build, a field that was absent or is absent now is a difference', async () => {
  const service = (state, writes = []) => ({
    writes,
    service: { read: async () => ({ ...state }), store: async (rpc, value) => {
      writes.push(value);
      for (const field of Object.keys(state)) delete state[field];
      Object.assign(state, value);
    } },
  });
  for (const [found, current] of [[{ enabled: true }, { enabled: true, adaptation: 'fast' }], [{ enabled: true, adaptation: 'fast' }, { enabled: true }]]) {
    const { service: setting, writes } = service({ ...current });
    await restoreSettings(null, { service: found }, { sameBuild: true, settings: { service: setting } });
    assert.deepEqual(writes, [found]);
  }
});

test('a restore of a static address waits for the address that the Mini uses on its Wi-Fi network', async () => {
  const settings = { hostname: 'a', ipv4_mode: 'static', ipv4_static: { address: '10.0.0.9' } };
  const lease = { hostname: 'a', ipv4_ready: true, ipv4_address: '10.0.0.50', dhcp_lease: { ip: '10.0.0.50' } };
  const fixed = { hostname: 'a', ipv4_ready: true, ipv4_address: '10.0.0.9', dhcp_lease: {} };
  const reads = async (wifi, states) => {
    let count = 0;
    await SETTINGS.networkSettings.store(async method => {
      if (method === 'getWifiSettings') return wifi;
      if (method === 'getNetworkState') return states[Math.min(count++, states.length - 1)];
    }, settings);
    return count;
  };
  assert.equal(await reads({ ssid: 'home', static_ssid: 'office' }, [lease]), 1);
  assert.equal(await reads({ ssid: 'home', static_ssid: 'home' }, [lease, fixed]), 2);
  assert.equal(await reads({ ssid: '', static_ssid: '' }, [lease, fixed]), 2);
  const sameAddress = { ...lease, ipv4_address: '10.0.0.9', dhcp_lease: { ip: '10.0.0.9' } };
  assert.equal(await reads({ ssid: '', static_ssid: '' }, [sameAddress, fixed]), 2);
});
