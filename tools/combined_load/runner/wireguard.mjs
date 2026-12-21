import { execFile, execFileSync, spawn } from 'node:child_process';
import crypto from 'node:crypto';
import dgram from 'node:dgram';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const run = promisify(execFile);
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const source = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', 'wireguard_peer');
const isRoot = () => process.getuid?.() === 0;

export function serverRefusal() {
  if (process.platform !== 'linux') return 'the WireGuard server of the tests needs Linux';
  try {
    execFileSync('go', ['version'], { stdio: 'ignore' });
  } catch {
    return 'the WireGuard server of the tests needs Go';
  }
  try {
    if (!isRoot()) execFileSync('sudo', ['-n', 'true'], { stdio: 'ignore' });
  } catch {
    return 'the WireGuard server of the tests needs sudo without a password';
  }
  return null;
}

function keyPair() {
  const { privateKey, publicKey } = crypto.generateKeyPairSync('x25519');
  const raw = (key, type) => key.export({ format: 'der', type }).subarray(-32).toString('base64');
  return { privateKey: raw(privateKey, 'pkcs8'), publicKey: raw(publicKey, 'spki') };
}

const withSocket = use => new Promise((resolve, reject) => {
  const socket = dgram.createSocket('udp4');
  socket.once('error', reject);
  use(socket, () => {
    const { address, port } = socket.address();
    socket.close(() => resolve({ address, port }));
  });
});

/**
 * Starts a WireGuard server on this machine for one Mini. `conf` is the
 * client's config file; it sends everything into the VPN, as the file of a
 * common VPN server does. `address` is the Mini's address in the VPN, which
 * this machine then reaches. stop() and start() restart the server with the
 * same keys.
 */
export async function startServer({ url }) {
  const build = fs.mkdtempSync(path.join(os.tmpdir(), 'wireguard-peer-'));
  try {
    return await serve(build, url);
  } catch (error) {
    fs.rmSync(build, { recursive: true, force: true });
    throw error;
  }
}

async function serve(build, url) {
  const binary = path.join(build, 'wireguard-peer');
  await run('go', ['build', '-buildvcs=false', '-o', binary, '.'], { cwd: source, timeout: 180_000 });
  const here = (await withSocket((socket, done) => socket.connect(51820, new URL(url).hostname, done))).address;
  const listenPort = (await withSocket((socket, done) => socket.bind(0, done))).port;
  const server = keyPair();
  const mini = keyPair();
  const presharedKey = crypto.randomBytes(32).toString('base64');
  const network = `10.213.${crypto.randomInt(256)}`;
  const settings = {
    interface: `jkwg${process.pid % 100000}`, privateKey: server.privateKey, devicePublicKey: mini.publicKey, presharedKey,
    listenPort, address: `${network}.1`, deviceAddress: `${network}.2`, mtu: 1420,
  };
  let child = null;
  const start = async () => {
    const [command, ...args] = isRoot() ? [binary] : ['sudo', '-n', binary];
    child = spawn(command, args, { stdio: ['pipe', 'pipe', 'pipe'] });
    let errors = '';
    child.stderr.on('data', data => { errors += data; });
    const started = new Promise((resolve, reject) => {
      child.stdout.once('data', resolve);
      child.once('error', reject);
      child.once('exit', code => reject(new Error(`the WireGuard server ended with ${code}: ${errors.trim()}`)));
    });
    child.stdin.write(`${JSON.stringify(settings)}\n`);
    await started;
  };
  const stop = async () => {
    const ending = child;
    child = null;
    if (!ending || ending.exitCode !== null) return;
    const ended = new Promise(resolve => ending.once('exit', resolve));
    ending.stdin.end();
    await ended;
  };
  await start();
  return {
    conf: [
      '[Interface]', `PrivateKey = ${mini.privateKey}`, `Address = ${network}.2/24`, 'DNS = 10.213.0.53', '',
      '[Peer]', `PublicKey = ${server.publicKey}`, `PresharedKey = ${presharedKey}`, `Endpoint = ${here}:${listenPort}`,
      'AllowedIPs = 0.0.0.0/0, ::/0', '',
    ].join('\n'),
    address: settings.deviceAddress,
    devicePublicKey: mini.publicKey,
    secrets: [mini.privateKey, presharedKey],
    start,
    stop,
    close: async () => {
      await stop();
      fs.rmSync(build, { recursive: true, force: true });
    },
  };
}

export const NO_CONFIG = { enabled: false, addresses: [], peers: [] };
// A test stores NO_CONFIG when it ends. A stored key reads back as a mask and
// cannot be stored again, so a Mini with a config of its own is left alone.
export const OWN_CONFIG = 'the Mini has a WireGuard config of its own';
const TEST_PEER = 'JetKVM Mini test server';
const isTestConfig = settings => settings.peers.length > 0 && settings.peers.every(peer => peer.name === TEST_PEER);
export const hasOwnConfig = settings =>
  (Boolean(settings.private_key) || settings.peers.length > 0 || settings.addresses.length > 0) && !isTestConfig(settings);
export const RECENT_HANDSHAKE_SECONDS = 180;
export const connected = status => Boolean(status?.up) &&
  status.peers.some(peer => peer.secondsSinceHandshake < RECENT_HANDSHAKE_SECONDS);

export async function useConfig(rpc, conf) {
  const { ipv6_left_out: _, ...settings } = await rpc('parseWireguardConfig', { text: conf });
  const peers = settings.peers.map(peer => ({ ...peer, name: TEST_PEER }));
  await rpc('setWireguardSettings', { settings: { ...settings, peers, enabled: true } });
}

export function wireguardSwitch({ page, url, rpc, serve = startServer }) {
  let server = null;
  const lan = () => (typeof url === 'function' ? url() : url);
  const onTunnel = () => {
    try {
      return server !== null && new URL(page.url()).hostname === server.address;
    } catch {
      return false;
    }
  };
  return {
    prepare: async () => {
      if (hasOwnConfig(await rpc('getWireguardSettings'))) throw new Error(`${OWN_CONFIG}; run with --without=wireguard`);
    },
    on: async () => {
      server ??= await serve({ url: lan() });
      await useConfig(rpc, server.conf);
      const end = Date.now() + 60_000;
      for (;;) {
        const status = await rpc('getWireguardStatus');
        if (connected(status)) break;
        if (Date.now() >= end) throw new Error(`the Mini has no WireGuard connection after 60 s: ${JSON.stringify(status)}`);
        await sleep(250);
      }
      await page.goto(`${lan().startsWith('https:') ? 'https' : 'http'}://${server.address}/`, { waitUntil: 'domcontentloaded' });
    },
    off: async () => {
      try {
        if (onTunnel()) await page.goto(lan(), { waitUntil: 'domcontentloaded' });
        // Each run turns every switch off, also one without WireGuard states.
        const settings = await rpc('getWireguardSettings').catch(error => {
          if (/not found/i.test(error.message)) return null;
          throw error;
        });
        if (settings && isTestConfig(settings)) await rpc('setWireguardSettings', { settings: NO_CONFIG });
      } finally {
        await server?.close();
        server = null;
      }
    },
    isOn: async () => connected(await rpc('getWireguardStatus').catch(() => null)) && onTunnel(),
    sample: async () => {
      // The recorder drops a sample after 900 ms, and with it where the page is.
      const status = await Promise.race([rpc('getWireguardStatus', {}, 2000).catch(() => null), sleep(800).then(() => null)]);
      return { connected: status ? connected(status) : null, onTunnel: onTunnel(),
        secondsSinceHandshake: status?.peers[0]?.secondsSinceHandshake ?? null };
    },
  };
}
