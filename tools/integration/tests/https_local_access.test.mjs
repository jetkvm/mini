import assert from 'node:assert/strict';
import net from 'node:net';
import { test } from 'node:test';
import tls from 'node:tls';
import { pageRpc } from '../../combined_load/runner/page.mjs';
import { connect, until } from '../lib/mini.mjs';
import { KEY_FILE, NO_KEY, cleanState, join, tailnetAddress, tunnelHttp } from '../lib/tailscale.mjs';
import { localAccessOnThroughHost } from '../lib/tailscale_host.mjs';

// Local network access off with the Mini's HTTPS port open. The switch
// promises that the Mini does not answer on its local address.
// On the HTTPS port an answered TLS handshake is an answer too: the port
// must end a connection from the local network before its TLS session, as
// the HTTP port ends one before any HTTP exchange.
//
// The test does not restart the Mini, so this machine's tunnel to the Mini is
// the same from the join to the end. If that tunnel is dead at the end all
// the same, the cleanup turns local network access on through the bench's
// host.
const setting = mode => ({ state: { mode, certificate: '', privateKey: '' } });
// A router can leave the Mini's router solicitations unanswered; its
// periodic advertisements came up to 64 s apart on a test network.
const PREFIX_SECONDS = 120;

// A TLS client on a new connection to the Mini's port 443: whether the
// handshake completed, and how many bytes the Mini sent in all.
const handshake = (host, timeoutMs = 8000) => new Promise(resolve => {
  const socket = net.connect({ host, port: 443 });
  let done = false;
  const end = secure => {
    if (done) return;
    done = true;
    const bytes = socket.bytesRead;
    socket.destroy();
    resolve({ secure, bytes });
  };
  socket.setTimeout(timeoutMs, () => end(false));
  socket.on('error', () => end(false));
  socket.on('close', () => end(false));
  socket.on('connect', () => {
    const client = tls.connect({ socket, rejectUnauthorized: false });
    client.on('secureConnect', () => end(true));
    client.on('error', () => end(false));
  });
});
// What a request on a new connection to the Mini's port 80 gets: true when
// the Mini sent an answer.
const answersHttp = (host, timeoutMs = 5000) => new Promise(resolve => {
  const socket = net.connect({ host, port: 80 });
  const end = value => { socket.destroy(); resolve(value); };
  socket.setTimeout(timeoutMs, () => end(false));
  socket.on('connect', () => socket.write(`GET /device/status HTTP/1.1\r\nHost: ${net.isIPv6(host) ? `[${host}]` : host}\r\n\r\n`));
  socket.on('data', () => end(true));
  socket.on('error', () => end(false));
  socket.on('close', () => end(false));
});

test('with local network access off, port 443 ends a connection from the local network before a TLS session, and the page over HTTPS works at the Tailscale address',
  { timeout: 540_000 }, async t => {
    if (!KEY_FILE) {
      t.skip(NO_KEY);
      return;
    }
    const mini = await connect();
    const local = new URL(mini.url).hostname;
    const capabilities = await mini.rpc('getDeviceCapabilities');
    if (!capabilities.includes('tls')) {
      await mini.close();
      t.skip('this firmware has no HTTPS port');
      return;
    }
    const found = (await mini.rpc('getTLSState')).mode;
    let address = null;
    let tunnel = null;
    t.after(async () => {
      try {
        await tunnel?.close().catch(() => undefined);
        if (address && !(await answersHttp(local))) {
          // Any session turns local network access on. First a new page
          // through this machine's tunnel; if the tunnel is dead, through the
          // bench's host.
          const context = await mini.page.context().browser().newContext();
          try {
            const page = await context.newPage();
            await page.goto(`http://${address}/`, { waitUntil: 'domcontentloaded', timeout: 20_000 });
            await pageRpc(page)('setLocalAccess', { enabled: true }, 30_000);
          } catch {
            await localAccessOnThroughHost(address);
          } finally {
            await context.close();
          }
          await until(() => answersHttp(local), Boolean, 60);
        }
        await mini.open();
        await mini.rpc('setLocalAccess', { enabled: true });
        if (found !== 'custom') await mini.rpc('setTLSState', setting(found), 30_000);
        await cleanState(mini);
      } finally {
        await mini.close();
      }
    });

    await cleanState(mini);
    // With an IPv6 address from a router's prefix, the Mini has a second
    // address on the local network. close() stores the network settings as
    // found.
    let routed = null;
    if (capabilities.includes('ipv6')) {
      const settings = await mini.rpc('getNetworkSettings');
      await mini.rpc('setNetworkSettings', { settings: { ...settings, ipv6_mode: 'slaac' } });
      const state = await until(() => mini.rpc('getNetworkState'), now => now.ipv6_addresses.length > 0, PREFIX_SECONDS)
        .catch(() => null);
      routed = state?.ipv6_addresses[0].address ?? null;
      t.diagnostic(routed ? 'the steps at an IPv6 address ran'
        : `no router of this network advertised an IPv6 prefix in ${PREFIX_SECONDS} s: the steps at an IPv6 address did not run`);
    }
    address = tailnetAddress(await join(mini));
    if ((await mini.rpc('getTLSState')).mode === 'disabled') await mini.rpc('setTLSState', setting('self-signed'), 30_000);
    await until(() => handshake(local), now => now.secure, 30);
    if (routed) {
      // Both ports answer at the IPv6 address while local network access is on.
      await until(() => answersHttp(routed), Boolean, 20);
      assert.equal((await until(() => handshake(routed), now => now.secure, 20)).secure, true);
    }
    assert.equal(await tunnelHttp(address, 30_000), 200, 'HTTP reaches the Mini through the tunnel');

    // The page over HTTPS at the Tailscale address, with a session. Its
    // connection came through Tailscale, so it may turn local network access
    // off.
    tunnel = await mini.page.context().browser().newContext({ ignoreHTTPSErrors: true });
    const page = await tunnel.newPage();
    await until(() => page.goto(`https://${address}/`, { waitUntil: 'domcontentloaded', timeout: 15_000 }), () => true, 90);
    const rpc = pageRpc(page);
    assert.equal((await handshake(local)).secure, true, 'port 443 on the local address serves before the switch goes off');
    assert.deepEqual(await until(() => rpc('getLocalAccess'), () => true, 90), { enabled: true, remoteSession: true });
    assert.deepEqual(await rpc('setLocalAccess', { enabled: false }), { enabled: false, remoteSession: true });

    // From the local network: no answer on port 80, and on port 443 no
    // handshake and not one byte of a TLS record.
    assert.equal(await answersHttp(local), false, 'port 80 on the local address gives no answer');
    for (let attempt = 0; attempt < 3; attempt++) {
      assert.deepEqual(await handshake(local), { secure: false, bytes: 0 }, 'port 443 on the local address ends the connection before a TLS session');
    }
    if (routed) {
      assert.equal(await answersHttp(routed), false, 'port 80 on the IPv6 address gives no answer');
      assert.deepEqual(await handshake(routed), { secure: false, bytes: 0 }, 'port 443 on the IPv6 address ends the connection before a TLS session');
    }
    // Through Tailscale the HTTPS port serves: a new handshake, and the
    // session of the HTTPS page is still there.
    assert.equal((await handshake(address)).secure, true, 'port 443 on the Tailscale address completes a handshake');
    assert.deepEqual(await rpc('getLocalAccess'), { enabled: false, remoteSession: true });

    // On again through the HTTPS page: both local ports answer.
    assert.deepEqual(await rpc('setLocalAccess', { enabled: true }), { enabled: true, remoteSession: true });
    await until(() => answersHttp(local), Boolean, 30);
    assert.equal((await handshake(local)).secure, true, 'port 443 on the local address serves again');
  });
