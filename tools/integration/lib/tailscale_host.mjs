// The bench's host as a second tailnet peer, for a Mini that this machine
// cannot reach any more.
//
// "Web interface through Tailscale only" closes the Mini's local address,
// and only a session can turn it off. A test that turns it on reaches the
// Mini through this machine's tunnel. When that tunnel is dead, the Mini
// would stay closed to this machine, so a test's cleanup has this second way:
// the page runs in the host's Chrome, which this module drives over Chrome's
// debugging port through SSH.
import { execFile, spawn } from 'node:child_process';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { benchFile, readBench } from '../../combined_load/runner/build.mjs';
import { pageRpc } from '../../combined_load/runner/page.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
const run = promisify(execFile);
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const DEBUG_PORT = 9333;
const UNIT = 'jetkvm-tailscale-only-off';
const PROFILE = '/tmp/jetkvm-tailscale-only-off';
// The user's desktop session, where the walk starts its page too.
const SESSION = 'export XDG_RUNTIME_DIR=/run/user/$(id -u); ' +
  "eval \"$(systemctl --user show-environment | grep -E '^(WAYLAND_DISPLAY|DISPLAY|XAUTHORITY|XDG_SESSION_TYPE)=' | sed 's/^/export /')\"; ";

/**
 * Turns "Web interface through Tailscale only" off through the bench's host.
 * address: the Mini's Tailscale IPv4 address. Resolves with the setting as
 * the Mini reports it after the call. Rejects when the bench names no host,
 * or the host has no path to the address, or no Chrome.
 */
export async function tailscaleOnlyOffThroughHost(address) {
  const host = readBench(benchFile(root, process.env.INTEGRATION_BENCH)).JETKVM_REMOTE_HOST;
  if (!host) throw new Error('the bench file names no host (JETKVM_REMOTE_HOST)');
  const ssh = command => run('ssh', ['-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', host, command], { timeout: 30_000 })
    .then(result => result.stdout.trim());
  const reached = await ssh(`curl -s -m 10 -o /dev/null -w '%{http_code}' http://${address}/device/status; true`);
  if (reached !== '200') throw new Error(`the host does not reach the Mini's Tailscale address (HTTP ${reached})`);
  // Headless Chrome with the basic password store: with the desktop's
  // keyring, Chrome started over SSH waits for the keyring and loads nothing.
  await ssh(SESSION + `systemctl --user stop ${UNIT} 2>/dev/null; ` +
    `systemd-run --user --quiet --collect --unit=${UNIT} google-chrome --headless=new --password-store=basic ` +
    `--remote-debugging-port=${DEBUG_PORT} --user-data-dir=${PROFILE} --no-first-run --no-default-browser-check about:blank`);
  const forward = spawn('ssh', ['-o', 'BatchMode=yes', '-N', '-L', `${DEBUG_PORT}:127.0.0.1:${DEBUG_PORT}`, host], { stdio: 'ignore' });
  try {
    const require = createRequire(path.join(root, 'frontend', 'jetkvm-ui', 'node_modules') + path.sep);
    const { chromium } = require('playwright-core');
    let browser = null;
    for (let attempt = 0; attempt < 20 && !browser; attempt++) {
      await sleep(1500);
      browser = await chromium.connectOverCDP(`http://127.0.0.1:${DEBUG_PORT}`).catch(() => null);
    }
    if (!browser) throw new Error("no connection to the host's Chrome");
    const page = await (browser.contexts()[0] ?? await browser.newContext()).newPage();
    await page.goto(`http://${address}/`, { waitUntil: 'domcontentloaded', timeout: 60_000 });
    // A call waits 15 s for the page's RPC channel; the session over the
    // tailnet can take longer.
    const rpc = pageRpc(page);
    for (let attempt = 0; ; attempt++) {
      try {
        return await rpc('setTailscaleOnlyAccess', { enabled: false }, 30_000);
      } catch (error) {
        if (attempt >= 3) throw error;
      }
    }
  } finally {
    forward.kill();
    await ssh(SESSION + `systemctl --user stop ${UNIT}; rm -rf ${PROFILE}; true`).catch(() => undefined);
  }
}
