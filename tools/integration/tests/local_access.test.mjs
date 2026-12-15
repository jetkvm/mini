import assert from 'node:assert/strict';
import net from 'node:net';
import { test } from 'node:test';
import { diagnostics, pageRpc } from '../../combined_load/runner/page.mjs';
import { tailnetPath } from '../../combined_load/runner/tailscale.mjs';
import { connect, until } from '../lib/mini.mjs';
import { KEY_FILE, cleanState, join, status, tailnetAddress, tunnelHttp } from '../lib/tailscale.mjs';
import { localAccessOnThroughHost } from '../lib/tailscale_host.mjs';

// Local network access: while it is off, the web server answers on the
// Mini's Tailscale address only. Only a remote session may turn it off; any
// session, and the Mini's screen, may turn it on. While it is off, the Mini
// keeps its last remote way in.
const NEEDS_REMOTE = /Open the web interface through Tailscale or JetKVM Cloud to turn this off/;
const LAST_WAY = /Turn on local network access first: this is the last remote way in/;

// What one request on a new connection to the Mini's local address gets: the
// HTTP status, null when the Mini closed the connection without an answer, or
// 'nothing' when it did neither in time. The Mini keeps an answered
// connection open, so the status line ends the wait.
const localAnswer = (url, timeoutMs = 5000) => new Promise(resolve => {
  const { hostname, port } = new URL(url);
  const socket = net.connect({ host: hostname, port: Number(port) || 80 });
  let received = '';
  let answered = false;
  const done = value => {
    if (answered) return;
    answered = true;
    socket.destroy();
    resolve(value);
  };
  const ended = () => done(received ? Number(received.split(' ')[1]) : null);
  socket.setTimeout(timeoutMs, () => done('nothing'));
  socket.on('connect', () => socket.write(`GET /device/status HTTP/1.1\r\nHost: ${hostname}\r\n\r\n`));
  socket.on('data', chunk => {
    received += chunk;
    if (received.includes('\r\n')) ended();
  });
  socket.on('error', ended);
  socket.on('close', ended);
});

test('a session from the local network reads local network access and cannot turn it off', { timeout: 120_000 }, async t => {
  const mini = await connect();
  t.after(() => mini.close());
  assert.deepEqual(await mini.rpc('getLocalAccess'), { enabled: true, remoteSession: false });
  await assert.rejects(mini.rpc('setLocalAccess', { enabled: false }), NEEDS_REMOTE);
  assert.deepEqual(await mini.rpc('getLocalAccess'), { enabled: true, remoteSession: false });
  assert.equal(await localAnswer(mini.url), 200, 'the local address answers');
  assert.deepEqual(await mini.rpc('setLocalAccess', { enabled: true }), { enabled: true, remoteSession: false });
  assert.equal(await localAnswer(mini.url), 200);
});

test('turned off through Tailscale, the Mini answers on its Tailscale address only and keeps Tailscale, until it is turned on', { timeout: 600_000 }, async t => {
  const mini = await connect();
  let joinedHere = false;
  let tunnel = null;
  let address = null;
  const openTunnel = async () => {
    const page = await mini.page.context().browser().newPage();
    await until(() => page.goto(`http://${address}/`, { waitUntil: 'domcontentloaded', timeout: 15_000 }), () => true, 90);
    const rpc = pageRpc(page);
    await until(() => rpc('getLocalAccess'), () => true, 90);
    return { page, rpc };
  };
  t.after(async () => {
    try {
      if (address) {
        await until(async () => {
          await tunnel?.page.close().catch(() => undefined);
          tunnel = null;
          if (await localAnswer(mini.url) === 200) return true;
          try {
            tunnel = await openTunnel();
            await tunnel.rpc('setLocalAccess', { enabled: true });
          } catch {
            await localAccessOnThroughHost(address);
          }
          return await localAnswer(mini.url) === 200;
        }, Boolean, 240);
      }
      await tunnel?.page.close().catch(() => undefined);
      await mini.open();
      if (joinedHere) await cleanState(mini);
    } finally {
      await mini.close();
    }
  });

  let joined = await status(mini);
  if (KEY_FILE) {
    await cleanState(mini);
    joinedHere = true;
    joined = await join(mini);
  } else if (!(joined.running && joined.self?.online && tailnetAddress(joined) &&
               await tailnetPath(tailnetAddress(joined)) !== null)) {
    t.skip('the Mini is not on a tailnet of this machine, and JETKVM_TAILSCALE_AUTH_KEY_FILE is not set');
    return;
  }
  const cloudRegistered = (await mini.rpc('getCloudState')).connected;
  address = tailnetAddress(joined);
  assert.equal(await tunnelHttp(address, 30_000), 200, 'HTTP reaches the Mini through the tunnel');
  assert.equal(await localAnswer(mini.url), 200, 'the local address answers before the switch goes off');

  tunnel = await openTunnel();
  assert.deepEqual(await tunnel.rpc('getLocalAccess'), { enabled: true, remoteSession: true });
  assert.deepEqual(await tunnel.rpc('setLocalAccess', { enabled: false }), { enabled: false, remoteSession: true });

  for (let attempt = 0; attempt < 3; attempt++) {
    assert.equal(await localAnswer(mini.url), null, 'the Mini closes a connection to its local address without an answer');
  }
  assert.equal(await tunnelHttp(address, 30_000), 200, 'the Tailscale address still serves');
  assert.deepEqual(await tunnel.rpc('getLocalAccess'), { enabled: false, remoteSession: true });
  const stats = await (await fetch(`http://${address}/webrtc/stats`, { signal: AbortSignal.timeout(10_000) })).json();
  assert.equal(stats.peerConnected, true);

  if (cloudRegistered) {
    t.diagnostic('the Mini is registered with JetKVM Cloud, so Tailscale is not its last remote way: the refusal steps did not run');
  } else {
    await assert.rejects(tunnel.rpc('setTailscaleConfig', { enabled: false }), LAST_WAY);
    await assert.rejects(tunnel.rpc('setTailscaleConfig', { enabled: true, authKey: 'tskey-auth-integration-placeholder' }), LAST_WAY);
    await assert.rejects(tunnel.rpc('setTailscaleControlURL', { controlURL: 'https://headscale.invalid:8443' }), LAST_WAY);
    await assert.rejects(tunnel.rpc('logoutTailscale'), LAST_WAY);
    const now = await tunnel.rpc('getTailscaleStatus');
    assert.equal(now.running && now.enabled, true, 'Tailscale stays up');
    assert.equal(await tunnelHttp(address, 30_000), 200);
  }

  const restartAt = Date.now();
  tunnel.rpc('reboot', { force: true }, 5000).catch(() => undefined);
  await until(async () => (await diagnostics(`http://${address}`)).uptimeSeconds,
    seconds => seconds < (Date.now() - restartAt) / 1000 - 2, 180);
  await tunnel.page.close().catch(() => undefined);
  tunnel = null;
  assert.equal(await tunnelHttp(address, 30_000), 200, 'the Tailscale address serves after the restart');
  assert.equal(await localAnswer(mini.url), null, 'the local address stays closed after the restart');
  tunnel = await openTunnel();
  assert.deepEqual(await tunnel.rpc('getLocalAccess'), { enabled: false, remoteSession: true });

  assert.deepEqual(await tunnel.rpc('setLocalAccess', { enabled: true }), { enabled: true, remoteSession: true });
  assert.equal(await localAnswer(mini.url), 200, 'the local address answers again');
});
