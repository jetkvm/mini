import assert from 'node:assert/strict';
import path from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';
import { benchFile, readBench } from '../../combined_load/runner/build.mjs';
import { hostAccessPoint } from '../lib/host_access_point.mjs';
import { connect, until } from '../lib/mini.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const bench = readBench(benchFile(root, process.env.INTEGRATION_BENCH ?? ''));
const second = bench.JETKVM_WIFI_SECOND_SSID;
const skip = bench.JETKVM_SKU !== 'jetkvm-mini-wireless' ? 'the Mini has no Wi-Fi'
  : !second ? 'the bench file names no second Wi-Fi network (JETKVM_WIFI_SECOND_SSID)'
  : !bench.JETKVM_REMOTE_HOST ? 'needs a host that sends the second network (JETKVM_REMOTE_HOST)'
  : false;
const CHANNEL = 1;
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

// The Mini leaves its network for a restart or a removed network: the page's
// session ends. The channel comes about 2 s after the connection.
async function backOnline(mini, seconds, ssid = null) {
  await sleep(5000);
  return until(async () => {
    await mini.open();
    return mini.rpc('getWifiSettings');
  }, settings => !settings.applying && settings.connected && settings.channel > 0 && (ssid === null || settings.ssid === ssid), seconds);
}

// The scan lists each network once, with its strongest access point.
async function scan(mini) {
  await mini.rpc('scanWifiNetworks', { refresh: true });
  return (await until(() => mini.rpc('scanWifiNetworks', {}), now => !now.scanning, 60)).networks;
}

const named = (networks, ssid) => networks.find(network => network.ssid === ssid) ?? null;

// A dual-band network whose 2.4 GHz access point refuses the Mini (as UniFi
// band steering does with reason 202) and whose 5 GHz access point admits it.
// The host sends the network on 2.4 GHz with another password, stronger than
// the network's own access points at the Mini.
test('the Mini joins a network on 5 GHz at start-up when the network\'s stronger 2.4 GHz access point rejects the handshake', { timeout: 900_000, skip }, async t => {
  const mini = await connect();
  let accessPoint = null;
  let stored = false;
  let home = null;
  t.after(async () => {
    const errors = [];
    const step = async run => {
      try {
        await run();
      } catch (error) {
        errors.push(error);
      }
    };
    await step(() => accessPoint?.stop());
    if (stored) {
      await step(async () => {
        const settings = await until(async () => {
          await mini.open();
          return mini.rpc('getWifiSettings');
        }, () => true, 240);
        if (settings.networks.some(network => network.ssid === second)) await mini.rpc('removeWifiNetwork', { ssid: second });
      });
    }
    if (home) await step(() => backOnline(mini, 240, home));
    await step(() => mini.close());
    if (errors.length) throw new AggregateError(errors, errors.map(error => error.message).join('; '));
  });
  const host = await hostAccessPoint(t, mini);
  if (!host) return;
  const password = await host.secret('MINI_E2E_SECOND_PASSWORD');
  if (!password) {
    t.skip(`needs the password of ${second} as MINI_E2E_SECOND_PASSWORD in ~/.config/jetkvm-e2e.env on the host`);
    return;
  }
  const before = await mini.rpc('getWifiSettings');
  assert.ok(before.connected && before.ssid, `the Mini is on a Wi-Fi network: ${JSON.stringify(before)}`);
  if (before.band !== 'auto' || before.networks.some(network => network.ssid === second)) {
    t.skip(`needs the band auto and ${second} not saved: ${JSON.stringify(before)}`);
    return;
  }

  // The scan shows the network's 5 GHz access point only while it is the
  // strongest: before the host sends the network.
  const alone = named(await scan(mini), second);
  assert.ok(alone?.channel > 14, `the Mini sees ${second} on 5 GHz: ${JSON.stringify(alone)}`);

  home = before.ssid;
  accessPoint = await host.start({ ssid: second, channel: CHANNEL, seconds: 600 });
  let seen = [];
  const near = await until(async () => named(seen = await scan(mini), second), entry => entry?.channel === CHANNEL, 90).catch(error => {
    throw new Error(`the Mini does not see the host's access point of ${second} on channel ${CHANNEL} as the strongest: ${error.message}`);
  });
  t.diagnostic(`scan: ${second} on 5 GHz ${JSON.stringify(alone)}, from the host ${JSON.stringify(near)}; ${home} ${JSON.stringify(named(seen, home))}`);
  // The Mini tries the saved networks of a scan strongest first.
  const rival = seen.find(network => network.saved && network.ssid !== second && network.rssi >= near.rssi);
  if (rival) {
    t.skip(`the Mini would try the saved network ${rival.ssid} (${rival.rssi} dBm) before ${second} (${near.rssi} dBm) at start-up`);
    return;
  }

  stored = true;
  const reply = await mini.rpc('saveWifiNetwork', { ssid: second, password, connect: false });
  assert.equal(reply.connecting, false, `the Mini stays on ${home}`);

  const askedAt = Date.now();
  await mini.send('reboot', { force: true });
  await until(() => mini.restarted(askedAt), yes => yes, 120);
  const after = await backOnline(mini, 240);
  const mac = (await mini.rpc('getNetworkState')).mac_address.toLowerCase();
  const refused = (await accessPoint.mismatches()).filter(line => line.toLowerCase().includes(mac)).length;
  t.diagnostic(`after the restart: ${after.ssid}, channel ${after.channel}, rssi ${after.rssi}; ` +
    `handshakes of the Mini (${mac}) that the host refused: ${refused}`);
  assert.ok(refused > 0, 'the Mini tried the host\'s access point first');
  assert.equal(after.ssid, second);
  assert.ok(after.channel > 14, `the Mini is on 5 GHz: channel ${after.channel}`);
});
