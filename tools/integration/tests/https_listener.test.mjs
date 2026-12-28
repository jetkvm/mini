import assert from 'node:assert/strict';
import { once } from 'node:events';
import https from 'node:https';
import net from 'node:net';
import { after, test } from 'node:test';
import { pageRpc } from '../../combined_load/runner/page.mjs';
import { adoption, cloudKeysUrl, standInCloud } from '../lib/cloud.mjs';
import { connect, until } from '../lib/mini.mjs';

// The Mini's own HTTPS port (443), which the TLS setting of the access
// settings turns on. The port is a second listen socket of the HTTP server:
// one task serves both ports. So the port must cost almost no internal RAM
// beside a session (a second server task took 15 KiB, which is the room
// that a peer setup needs), and a client of port 443 must not hold port 80.

// A router can leave the Mini's router solicitations unanswered; its
// periodic advertisements came up to 64 s apart on a test network.
const PREFIX_SECONDS = 120;
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const stats = async (mini, ms = 10_000) => (await fetch(new URL('/webrtc/stats', mini.url), { signal: AbortSignal.timeout(ms) })).json();
// The highest of five readings, 1 s apart: a reading can catch a short peak
// of another task's memory use.
async function internalFree(mini) {
  const values = [];
  for (let i = 0; i < 5; i++) {
    values.push((await stats(mini)).internalHeapFree);
    await sleep(1000);
  }
  return Math.max(...values);
}
// One GET on port 443 with no certificate check, on a new connection.
// Without an agent the handshake is a full one. The client offers its
// key-exchange groups in a browser's order, X25519 first. Resolves with
// { status, certificate, resumed, group }, group being the one of a full
// handshake's key exchange; rejects when the port refuses.
const secureGet = (hostname, pathname, agent = new https.Agent({ keepAlive: false, maxCachedSessions: 0 })) => new Promise((resolve, reject) => {
  // A socket takes an IPv6 address without the brackets of a URL.
  const request = https.get({ hostname: hostname.replace(/^\[|\]$/g, ''), port: 443, path: pathname, rejectUnauthorized: false, agent, timeout: 10_000,
    ecdhCurve: 'X25519:prime256v1:secp384r1' }, answer => {
    const certificate = answer.socket.getPeerCertificate();
    const resumed = answer.socket.isSessionReused();
    const group = answer.socket.getEphemeralKeyInfo().name;
    answer.resume();
    answer.on('end', () => resolve({ status: answer.statusCode, certificate, resumed, group }));
  });
  request.on('timeout', () => request.destroy(new Error('no answer from port 443 in 10 s')));
  request.on('error', reject);
});
const setting = mode => ({ state: { mode, certificate: '', privateKey: '' } });

// The bench's Mini with its HTTPS port closed: { mini, hostname, closed(),
// open() }, or null when the test is skipped. closed() is whether port 443
// refuses a connection; open() sets "self-signed" and resolves with the
// first answer of the port. The test's end puts the TLS setting back as it
// was found, also when the test fails with the port open.
async function portClosed(t) {
  const mini = await connect();
  const { hostname, protocol } = new URL(mini.url);
  const closed = () => secureGet(hostname, '/device/status').then(() => false, error => error.code === 'ECONNREFUSED');
  let found = null;
  if (protocol === 'https:') {
    // The test reaches the Mini on its HTTP port while it closes the HTTPS port.
    await mini.close();
    t.skip('the bench reaches the Mini on its HTTPS port, which this test closes');
    return null;
  }
  t.after(async () => {
    try {
      if (found === null) return;
      // The page of connect() can have lost its session to an HTTPS page.
      await mini.open();
      if ((await mini.rpc('getTLSState')).mode === found) return;
      await mini.rpc('setTLSState', setting(found), 30_000);
      await until(closed, now => now === (found === 'disabled'), 20);
    } finally {
      await mini.close();
    }
  });
  const mode = (await mini.rpc('getTLSState')).mode;
  if (mode === 'custom') {
    // The Mini does not give out the private key, so the test cannot store the pair again.
    t.skip('the Mini has a custom certificate, which the test cannot put back');
    return null;
  }
  found = mode;
  if (found !== 'disabled') {
    await mini.rpc('setTLSState', setting('disabled'), 30_000);
    await until(closed, now => now, 20);
  }
  const open = async () => {
    await mini.rpc('setTLSState', setting('self-signed'), 30_000);
    return until(() => secureGet(hostname, '/device/status'), () => true, 20);
  };
  return { mini, hostname, closed, open };
}

test('"self-signed" serves the page and a session on port 443 for under 8 KiB of internal RAM, and "disabled" closes the port',
  { timeout: 240_000 }, async t => {
    const bench = await portClosed(t);
    if (!bench) return;
    const { mini, hostname, closed } = bench;
    assert.equal(await closed(), true, 'port 443 refuses a connection while the setting is "disabled"');
    const connects = (await stats(mini)).peerConnects;
    const freeBefore = await internalFree(mini);

    const first = await bench.open();
    assert.equal(first.status, 200);
    // The certificate names what a browser opens: the address, the Mini's
    // host name and its mDNS name.
    const names = (first.certificate.subjectaltname ?? '').split(', ');
    const own = (await mini.rpc('getNetworkSettings')).hostname;
    // A bench file can have the Mini's address or a name for it.
    for (const name of [...(net.isIPv4(hostname) ? [`IP Address:${hostname}`] : []), `DNS:${own}`, `DNS:${own}.local`]) {
      assert.ok(names.includes(name), `the certificate names ${name}; it names ${names.join(', ')}`);
    }
    // The server task runs the key exchange. The Mini takes P-256, which its
    // ECC hardware computes, and not the client's first offer.
    assert.equal(first.group, 'prime256v1');
    // The HTTP page keeps its session through the change.
    assert.equal(typeof await mini.rpc('getDeviceID'), 'string');
    assert.equal((await stats(mini)).peerConnects, connects, 'the HTTP page did not have to connect again');
    const freeOn = await internalFree(mini);
    t.diagnostic(`free internal RAM beside the HTTP page's session: ${freeBefore} B with the port closed, ${freeOn} B with it open`);
    assert.ok(freeBefore - freeOn < 8192, `the open port takes ${freeBefore - freeOn} B of internal RAM`);
    // A browser opens up to six connections at once to load the page. Only
    // the first one must need a full handshake, whose signature holds the
    // server task: the later ones resume its TLS session.
    const sessions = new https.Agent({ keepAlive: false });
    try {
      assert.equal((await secureGet(hostname, '/device/status', sessions)).resumed, false);
      assert.equal((await secureGet(hostname, '/device/status', sessions)).resumed, true,
        'the second connection of a client resumes the TLS session of its first');
    } finally {
      sessions.destroy();
    }

    // A page from port 443 gets the session: its signaling socket is wss.
    const context = await mini.page.context().browser().newContext({ ignoreHTTPSErrors: true });
    try {
      const page = await context.newPage();
      await until(() => page.goto(`https://${hostname}/`, { waitUntil: 'domcontentloaded', timeout: 20_000 }), () => true, 60);
      const rpc = pageRpc(page);
      assert.equal(typeof await until(() => rpc('getDeviceID'), () => true, 60), 'string');
      const tls = await rpc('getTLSState');
      assert.equal(tls.mode, 'self-signed');
      assert.equal(tls.applied, true);
      const now = await stats(mini);
      assert.equal(now.peerConnected, true);
      assert.deepEqual(Object.fromEntries(now.memoryBudget.tlsAdmissions.filter(one => one.denied > 0).map(one => [one.owner, one.denied])), {},
        'no memory reservation was refused');
      // The answer leaves before the port closes.
      await rpc('setTLSState', setting('disabled'), 30_000);
    } finally {
      await context.close();
    }
    await until(closed, now => now, 20);
    // Port 80 still serves.
    await mini.open();
    assert.equal((await mini.rpc('getTLSState')).mode, 'disabled');
  });

// The server task runs a TLS handshake only as far as the client's bytes go.
// A task that waited in the handshake for its client answered nothing on
// either port for 10 s. A port scan or a monitor that only connects is such
// a client. The limit is the time for which the walk allows no stats answer.
test('a client of port 443 that sends nothing does not hold port 80', { timeout: 120_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  await bench.open();
  const silent = net.connect({ host: hostname.replace(/^\[|\]$/g, ''), port: 443 });
  silent.on('error', () => undefined);
  try {
    await once(silent, 'connect');
    const times = [];
    for (let i = 0; i < 10; i++) {
      const startedAt = Date.now();
      await stats(mini, 20_000);
      times.push(Date.now() - startedAt);
      await sleep(200);
    }
    t.diagnostic(`/webrtc/stats on port 80 beside the silent connection: ${times.join(', ')} ms`);
    assert.ok(Math.max(...times) < 2000, `port 80 answered after ${Math.max(...times)} ms`);
    // Port 443 serves other clients too.
    assert.equal((await secureGet(hostname, '/device/status')).status, 200);
  } finally {
    silent.destroy();
  }
});

test('a browser that accepted the certificate warning loads every file of the page from port 443', { timeout: 240_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  await bench.open();
  const address = `https://${hostname}/`;
  const context = await mini.page.context().browser().newContext();
  try {
    const warning = await context.newPage();
    const refused = await warning.goto(address, { timeout: 20_000 }).then(() => null, error => error.message);
    assert.match(refused ?? '', /ERR_CERT_AUTHORITY_INVALID/, 'the browser shows its certificate warning first');
    await warning.locator('#details-button').waitFor({ timeout: 10_000 });
    await warning.bringToFront();
    await Promise.all([
      warning.waitForEvent('load', { timeout: 20_000 }),
      warning.keyboard.type('thisisunsafe'),
    ]);
    let previous = warning;
    for (let load = 0; load < 5; load++) {
      const page = await context.newPage();
      await previous.close();
      previous = page;
      const failed = [];
      page.on('requestfailed', request => failed.push(`${new URL(request.url()).pathname}: ${request.failure()?.errorText}`));
      await page.goto(address, { waitUntil: 'load', timeout: 30_000 });
      assert.deepEqual(failed, [], `load ${load + 1}: no request failed`);
      const rules = await page.evaluate(() => [...document.styleSheets].reduce((sum, sheet) => sum + sheet.cssRules.length, 0));
      assert.ok(rules > 100, `load ${load + 1}: the page has its styles (${rules} rules)`);
    }
  } finally {
    await context.close();
  }
});

async function keptConnectionCloses(t, start, prepare = async () => null) {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  await bench.open();
  const agent = new https.Agent({ keepAlive: true, maxSockets: 1 });
  let stop = null;
  let leave = null;
  try {
    leave = await prepare(mini);
    const socket = await new Promise((resolve, reject) => {
      const request = https.get({ hostname: hostname.replace(/^\[|\]$/g, ''), port: 443, path: '/', rejectUnauthorized: false, agent, timeout: 10_000 },
        answer => {
          const { socket } = answer;
          answer.resume();
          answer.on('end', () => resolve(socket));
        });
      request.on('timeout', () => request.destroy(new Error('no answer from port 443 in 10 s')));
      request.on('error', reject);
    });
    const closed = once(socket, 'close');
    await sleep(3000);
    assert.equal(socket.destroyed, false, 'the page file left its connection open');
    await mini.leave();
    stop = await start(mini);
    const outcome = await Promise.race([closed.then(() => 'closed'), sleep(10_000).then(() => 'open')]);
    assert.equal(outcome, 'closed', 'the Mini closed the kept connection when the session started');
  } finally {
    try {
      await stop?.();
    } finally {
      agent.destroy();
      await leave?.();
    }
  }
}

test('a kept connection of port 443 stays open while it waits, and closes when a page offers its session', { timeout: 180_000 },
  t => keptConnectionCloses(t, async mini => {
    const session = await mini.session();
    return () => session.close();
  }));

test('a kept connection of port 443 closes when a session starts through POST /webrtc/session', { timeout: 180_000 },
  t => keptConnectionCloses(t, async mini => {
    assert.equal(await mini.http('/webrtc/session', { method: 'POST' }), 200);
    return null;
  }));

let cloud = null;
after(() => cloud?.close());
test('a kept connection of port 443 closes when the cloud offers a session', {
  timeout: 240_000,
  skip: process.env.INTEGRATION_BENCH && !cloudKeysUrl() ? 'the bench file sets no JETKVM_MOCK_CLOUD_JWKS_URL' : false,
}, t => keptConnectionCloses(t, async mini => {
    await mini.leave();
    const sd = await mini.page.evaluate(async () => {
      const peer = new RTCPeerConnection();
      peer.addTransceiver('video', { direction: 'recvonly' });
      peer.createDataChannel('rpc');
      await peer.setLocalDescription(await peer.createOffer());
      window.__cloudPeer = peer;
      return btoa(JSON.stringify(peer.localDescription));
    });
    const session = cloud.session(() => undefined);
    session.offer(sd);
    return () => session.close();
  }, async mini => {
    cloud ??= standInCloud();
    const visit = await adoption(mini, cloud);
    try {
      await visit.adopt();
    } catch (error) {
      await visit.leave();
      throw error;
    }
    return () => visit.leave();
  }));

test('the Mini keeps its self-signed certificate when the mode is set again and through a restart', { timeout: 300_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  const before = (await bench.open()).certificate.fingerprint256;
  // "self-signed" for a Mini that has its certificate changes nothing, as
  // upstream: a new certificate would close the HTTPS sessions and end the
  // exception that a browser has stored. The Mini applies a change 1 s
  // after its answer.
  await mini.rpc('setTLSState', setting('self-signed'), 30_000);
  await sleep(3000);
  assert.equal((await secureGet(hostname, '/device/status')).certificate.fingerprint256, before,
    'the certificate is the one from before the second "self-signed"');
  const startedAt = Date.now();
  mini.rpc('reboot', { force: true }, 5000).catch(() => undefined);
  await until(() => mini.restarted(startedAt), restarted => restarted, 120);
  const after = await until(() => secureGet(hostname, '/device/status'), () => true, 60);
  assert.equal(after.status, 200);
  assert.equal(after.certificate.fingerprint256, before, 'the certificate is the one from before the restart');
  await mini.open();
  assert.equal((await mini.rpc('getTLSState')).mode, 'self-signed');
});

// The page's own requests, as its scripts make them: the browser decides
// which cookies it stores and sends. Resolves with the status.
const pageFetch = (page, pathname, method = 'GET', body = undefined) => page.evaluate(async ([address, verb, data]) => (await fetch(address, {
  method: verb, headers: data ? { 'Content-Type': 'application/json' } : {}, body: data ? JSON.stringify(data) : undefined,
})).status, [pathname, method, body]);

// Upstream has one login cookie without the Secure flag for HTTP and HTTPS.
// The Mini gives a login over HTTPS a cookie of another name with the flag,
// so that a browser never sends that login over HTTP. It is another name
// because a browser lets no HTTP answer replace a Secure cookie: with one
// name, the HTTP login would fail after a login over HTTPS.
test('a login over HTTPS gets a Secure cookie that the browser sends to port 443 only, and the HTTP login works beside it', { timeout: 300_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  await bench.open();
  const PASSWORD = 'HttpsLogin123';
  const context = await mini.page.context().browser().newContext({ ignoreHTTPSErrors: true });
  let password = false;
  let plain = null;
  try {
    const secure = await context.newPage();
    await until(() => secure.goto(`https://${hostname}/`, { waitUntil: 'domcontentloaded', timeout: 20_000 }), () => true, 60);
    password = true;
    assert.equal(await pageFetch(secure, '/auth/password-local', 'POST', { password: PASSWORD }), 201, 'the Mini takes a password over HTTPS');
    const stored = await context.cookies();
    const login = stored.find(cookie => cookie.name === '__Secure-authToken');
    assert.ok(login, `the browser has the login cookie of the HTTPS port; it has ${stored.map(cookie => cookie.name).join(', ') || 'no cookie'}`);
    assert.deepEqual({ secure: login.secure, httpOnly: login.httpOnly, sameSite: login.sameSite }, { secure: true, httpOnly: true, sameSite: 'Strict' });
    assert.equal(stored.some(cookie => cookie.name === 'authToken'), false, 'and no cookie without the flag');
    assert.equal(await pageFetch(secure, '/device'), 200, 'the browser sends the cookie to port 443');

    plain = await context.newPage();
    await until(() => plain.goto(`http://${hostname}/`, { waitUntil: 'domcontentloaded', timeout: 20_000 }), () => true, 60);
    assert.equal(await pageFetch(plain, '/device'), 401, 'the browser does not send the cookie to port 80');
    // The login over HTTP stores upstream's cookie, and is a login on both ports.
    assert.equal(await pageFetch(plain, '/auth/login-local', 'POST', { password: PASSWORD }), 200);
    assert.equal(await pageFetch(plain, '/device'), 200);
    assert.ok((await context.cookies()).some(cookie => cookie.name === 'authToken' && !cookie.secure));
    assert.equal(await pageFetch(secure, '/device'), 200, 'port 443 takes the cookie of the HTTP login');
  } finally {
    try {
      if (password) {
        // Whatever the state at a failure: a page of port 80 logs in and takes the password off.
        plain ??= await context.newPage();
        await until(() => plain.goto(`http://${hostname}/`, { waitUntil: 'domcontentloaded', timeout: 20_000 }), () => true, 60);
        await pageFetch(plain, '/auth/login-local', 'POST', { password: PASSWORD });
        assert.equal(await pageFetch(plain, '/auth/local-password', 'DELETE', { password: PASSWORD }), 200, 'the test\'s password is removed again');
      }
    } finally {
      await context.close();
    }
  }
});

// The HTTPS port is a listen socket of its own, for both address families.
// With an IPv6 address from a router's prefix, the Mini serves the page and
// a session on port 443 at that address too.
test('the HTTPS port serves the page and a session at the Mini\'s IPv6 address', { timeout: 420_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini } = bench;
  if (!(await mini.rpc('getDeviceCapabilities')).includes('ipv6')) return t.skip('the Mini has no IPv6 setting');
  // close() stores the network settings as found.
  const found = await mini.rpc('getNetworkSettings');
  await mini.rpc('setNetworkSettings', { settings: { ...found, ipv6_mode: 'slaac' } });
  let now = null;
  const waited = await until(async () => {
    now = null;
    now = await mini.rpc('getNetworkState');
    return now;
  }, value => value.ipv6_addresses.length > 0, PREFIX_SECONDS).catch(error => error);
  if (waited instanceof Error) {
    if (!Array.isArray(now?.ipv6_addresses)) throw waited;
    return t.skip(`no router of this network advertised an IPv6 prefix in ${PREFIX_SECONDS} s`);
  }
  const address = now.ipv6_addresses[0].address;
  await bench.open();
  const first = await until(() => secureGet(address, '/device/status'), () => true, 20);
  assert.equal(first.status, 200);
  assert.equal(first.group, 'prime256v1');
  t.diagnostic(`the certificate at the IPv6 address names ${first.certificate.subjectaltname}`);

  const context = await mini.page.context().browser().newContext({ ignoreHTTPSErrors: true });
  try {
    const page = await context.newPage();
    await until(() => page.goto(`https://[${address}]/`, { waitUntil: 'domcontentloaded', timeout: 20_000 }), () => true, 60);
    const rpc = pageRpc(page);
    assert.equal(typeof await until(() => rpc('getDeviceID'), () => true, 60), 'string');
    assert.equal((await rpc('getTLSState')).mode, 'self-signed');
    assert.equal((await stats(mini)).peerConnected, true);
  } finally {
    await context.close();
  }
});

test('Force HTTPS redirects only while the HTTPS listener is active', { timeout: 240_000 }, async t => {
  const bench = await portClosed(t);
  if (!bench) return;
  const { mini, hostname } = bench;
  const path = '/device/status?force_https_test=1';
  const plain = () => fetch(new URL(path, mini.url), { redirect: 'manual', signal: AbortSignal.timeout(10_000) });
  const force = enabled => ({ state: { forceHttps: enabled } });
  const originalForceHttps = (await mini.rpc('getTLSState')).forceHttps;
  assert.equal(typeof originalForceHttps, 'boolean');
  try {
    await mini.rpc('setTLSState', force(false));
    assert.equal((await mini.rpc('getTLSState')).forceHttps, false);
    assert.equal((await plain()).status, 200);
    await mini.rpc('setTLSState', force(true));
    assert.equal((await mini.rpc('getTLSState')).forceHttps, true);
    assert.equal((await plain()).status, 200);
    await bench.open();
    const redirect = await plain();
    assert.equal(redirect.status, 307);
    assert.equal(redirect.headers.get('location'), `https://${hostname}${path}`);
    assert.equal((await secureGet(hostname, path)).status, 200);
    await mini.rpc('setTLSState', setting('disabled'), 30_000);
    await until(bench.closed, now => now, 20);
    assert.equal((await plain()).status, 200);
  } finally {
    await mini.rpc('setTLSState', force(originalForceHttps));
  }
});
