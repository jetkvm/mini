import assert from 'node:assert/strict';
import { test } from 'node:test';
import { pageRpc } from '../../combined_load/runner/page.mjs';
import { connect, until } from '../lib/mini.mjs';
import { localAnswer } from '../lib/local_answer.mjs';
import { tunnelHttp } from '../lib/tailscale.mjs';
import { cleanState, importConfig, settings, skipWithOwnConfig, skipWithoutServer, startServer, status, store, whenConnected } from '../lib/wireguard.mjs';

const PRIVATE_KEY = 'YNqHbfBQKaGvzefSSbEMZZVnZJJoQvwUMqyZbNdWjEc=';
const PUBLIC_KEY = 'hQ1BK1DyC1iMjvW8yDoUgPI1Y9EX6PMYFGqDqE/tlVM=';
const SERVER_KEY = 'xTIBA5rboUvnH4htodjb6e697QjLERt1NAB4mZqp8Dg=';
const conf = (endpoint, rest = '') => `[Interface]\nPrivateKey = ${PRIVATE_KEY}\nAddress = 10.8.0.5/24\n${rest}` +
  `[Peer]\nPublicKey = ${SERVER_KEY}\nEndpoint = ${endpoint}\nAllowedIPs = 10.8.0.0/24\n`;

async function session(t) {
  const mini = await connect();
  if (await skipWithOwnConfig(t, mini)) {
    await mini.close();
    return {};
  }
  const undo = [];
  t.after(async () => {
    let failure;
    for (const step of [...undo.reverse(), () => mini.open(), () => cleanState(mini), () => mini.close()]) {
      try {
        await step();
      } catch (error) {
        failure ??= error;
      }
    }
    if (failure) throw failure;
  });
  await cleanState(mini);
  return { mini, later: step => undo.push(step) };
}

async function server(later, mini) {
  const started = await startServer({ url: mini.url });
  later(() => started.close());
  return started;
}

async function restart(mini) {
  const at = Date.now();
  mini.rpc('reboot', { force: true }, 5000).catch(() => undefined);
  await until(() => mini.restarted(at), Boolean, 120);
  await mini.open();
}

test('the Mini refuses settings that cannot work and keeps the stored ones, and gives no key out', { timeout: 90_000 }, async t => {
  const { mini } = await session(t);
  if (!mini) return;
  assert.ok((await mini.rpc('getDeviceCapabilities')).includes('wireguard'));
  await importConfig(mini, conf('192.0.2.1:51820'));
  const stored = await settings(mini);
  assert.equal(stored.private_key, '********');
  assert.equal(JSON.stringify([stored, await status(mini)]).includes(PRIVATE_KEY), false);
  assert.equal((await status(mini)).publicKey, PUBLIC_KEY, 'the key to enter on the server');
  const [peer] = stored.peers;
  for (const change of [{ addresses: [] }, { addresses: ['10.8.0.5/24', '10.9.0.5/24'] }, { addresses: ['fd00::5/64'] },
    { private_key: 'short' }, { mtu: 900 }, { peers: [] }, { peers: [peer, peer] }, { peers: [{ ...peer, allowed_ips: [] }] },
    { peers: [{ ...peer, public_key: PUBLIC_KEY }] }, { peers: [{ ...peer, endpoint: 'vpn.example.com:0' }] }]) {
    await assert.rejects(store(mini, { ...stored, ...change }), `${JSON.stringify(change)} is refused`);
    assert.deepEqual(await settings(mini), stored);
  }
});

test('a server that does not answer and a name that does not resolve show in the status', { timeout: 120_000 }, async t => {
  const { mini } = await session(t);
  if (!mini) return;
  await importConfig(mini, conf('192.0.2.1:51820'));
  const silent = await until(() => status(mini), now => now.peers[0]?.unanswered, 40);
  assert.equal(silent.up, true);
  assert.equal(silent.peers[0].secondsSinceHandshake, undefined);
  await importConfig(mini, conf('wireguard-server.invalid:51820'));
  const unknown = await until(() => status(mini), now => now.peers[0]?.unresolvedHost, 60);
  assert.equal(unknown.peers[0].unresolvedHost, 'wireguard-server.invalid');
});

test('Tailscale and WireGuard are not on at the same time', { timeout: 60_000 }, async t => {
  const { mini } = await session(t);
  if (!mini) return;
  assert.equal((await mini.rpc('getTailscaleConfig')).enabled, false, 'the bench starts with Tailscale off');
  await importConfig(mini, conf('192.0.2.1:51820'));
  await assert.rejects(mini.rpc('setTailscaleConfig', { enabled: true }), /WireGuard/);
  assert.equal((await mini.rpc('getTailscaleConfig')).enabled, false);
});

test('a browser in the VPN gets the page, the calls and the video through the tunnel only', { timeout: 180_000 }, async t => {
  const { mini, later } = await session(t);
  if (!mini) return;
  if (skipWithoutServer(t)) return;
  const vpn = await server(later, mini);
  await importConfig(mini, vpn.conf);
  await whenConnected(mini, 30);
  assert.equal(await tunnelHttp(vpn.address, 10_000), 200);
  assert.equal(await mini.http('/device/status'), 200);

  const page = await mini.page.context().browser().newPage({ ignoreHTTPSErrors: true });
  later(() => page.close());
  const rpc = pageRpc(page);
  await page.goto(`${new URL(mini.url).protocol}//${vpn.address}/`, { waitUntil: 'domcontentloaded' });
  await until(() => rpc('getDeviceID'), Boolean, 60);
  const pair = await page.evaluate(async () => {
    const stats = [...(await window.__kvmTestHooks._getPeerConnection().getStats()).values()];
    const { selectedCandidatePairId } = stats.find(entry => entry.type === 'transport');
    const used = stats.find(entry => entry.id === selectedCandidatePairId);
    return stats.find(entry => entry.id === used.remoteCandidateId).address;
  });
  assert.equal(pair, vpn.address, 'the session runs to the address in the VPN');
  const video = () => page.evaluate(async () => (await window.__kvmTestHooks.getInboundVideoStats())?.framesDecoded ?? 0);
  if (!(await rpc('getVideoState')).ready) {
    t.diagnostic('the Mini has no picture: video is not checked');
    return;
  }
  const first = await until(video, frames => frames > 0, 30);
  await until(video, frames => frames > first + 30, 30);
});

test('the tunnel comes back after a restart of the Mini and closes when WireGuard is turned off', { timeout: 300_000 }, async t => {
  const { mini, later } = await session(t);
  if (!mini) return;
  if (skipWithoutServer(t)) return;
  const vpn = await server(later, mini);
  await importConfig(mini, vpn.conf);
  await whenConnected(mini, 30);
  const stored = await settings(mini);
  await restart(mini);
  assert.deepEqual(await settings(mini), stored);
  await whenConnected(mini, 60);
  assert.equal(await tunnelHttp(vpn.address, 10_000), 200);
  for (let round = 1; round <= 3; round++) {
    await store(mini, { ...stored, enabled: false });
    await until(() => status(mini), now => !now.up, 10);
    assert.notEqual(await tunnelHttp(vpn.address, 3000), 200, `round ${round}: no answer while it is off`);
    await store(mini, { ...stored, enabled: true });
    await whenConnected(mini, 30);
    assert.equal(await tunnelHttp(vpn.address, 10_000), 200, `round ${round}: the stored keys still connect`);
  }
});

test('the Mini connects again after a restart of the server', { timeout: 420_000 }, async t => {
  const { mini, later } = await session(t);
  if (!mini) return;
  if (skipWithoutServer(t)) return;
  const vpn = await server(later, mini);
  await importConfig(mini, vpn.conf);
  await whenConnected(mini, 30);
  await vpn.stop();
  await vpn.start();
  // The new server knows no session and not where the Mini is, so it waits
  // for the next handshake of the Mini.
  assert.equal(await until(() => tunnelHttp(vpn.address, 3000), answer => answer === 200, 300), 200);
});

test('turned off through WireGuard, local network access leaves the address in the VPN open and the Mini keeps WireGuard', { timeout: 240_000 }, async t => {
  const mini = await connect();
  if (await skipWithOwnConfig(t, mini)) return mini.close();
  let vpn = null;
  let tunnel = null;
  const openTunnel = async () => {
    const page = await mini.page.context().browser().newPage({ ignoreHTTPSErrors: true });
    const rpc = pageRpc(page);
    await until(() => page.goto(`http://${vpn.address}/`, { waitUntil: 'domcontentloaded', timeout: 15_000 }), () => true, 60);
    await until(() => rpc('getLocalAccess'), () => true, 60);
    return { page, rpc };
  };
  t.after(async () => {
    try {
      if (vpn) {
        await until(async () => {
          if (await localAnswer(mini.url) === 200) return true;
          await tunnel?.page.close().catch(() => undefined);
          tunnel = await openTunnel();
          await tunnel.rpc('setLocalAccess', { enabled: true });
          return await localAnswer(mini.url) === 200;
        }, Boolean, 120);
      }
      await tunnel?.page.close().catch(() => undefined);
      await mini.open();
      await cleanState(mini);
    } finally {
      await vpn?.close();
      await mini.close();
    }
  });
  if (skipWithoutServer(t)) return;
  await cleanState(mini);
  if ((await mini.rpc('getCloudState')).connected) {
    t.skip('the Mini is registered with JetKVM Cloud, so WireGuard is not its last remote way');
    return;
  }
  vpn = await startServer({ url: mini.url });
  await importConfig(mini, vpn.conf);
  await whenConnected(mini, 30);
  tunnel = await openTunnel();
  assert.deepEqual(await tunnel.rpc('setLocalAccess', { enabled: false }), { enabled: false, remoteSession: true });
  assert.equal(await localAnswer(mini.url), null, 'the local address does not answer');
  assert.equal(await tunnelHttp(vpn.address, 10_000), 200, 'the address in the VPN does');
  const stored = await tunnel.rpc('getWireguardSettings');
  await assert.rejects(tunnel.rpc('setWireguardSettings', { settings: { ...stored, enabled: false } }), /last remote way in/);
  assert.equal(await tunnelHttp(vpn.address, 10_000), 200, 'the refused call left the tunnel as it was');
  assert.deepEqual(await tunnel.rpc('setLocalAccess', { enabled: true }), { enabled: true, remoteSession: true });
  assert.equal(await localAnswer(mini.url), 200);
});
