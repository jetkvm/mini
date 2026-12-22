import { execFile } from 'node:child_process';
import fs from 'node:fs';
import { promisify } from 'node:util';

const run = promisify(execFile);

export async function tailnetPath(address) {
  try {
    const { stdout } = await run('tailscale', ['status', '--json'], { timeout: 5000 });
    const peer = Object.values(JSON.parse(stdout).Peer ?? {}).find(node => node.TailscaleIPs?.includes(address));
    if (!peer) return null;
    return peer.CurAddr ? 'direct' : 'derp';
  } catch {
    return null;
  }
}

// Without a key file, the Mini uses the identity that it has, and the switch
// never sends authKey: an empty one would erase the stored key.
export function tailscaleSwitch({ page, url, rpc, withRpc = use => use(rpc), keyFile, path = tailnetPath }) {
  let address = null;
  let pathNow = null;
  let pathAt = 0;
  const lan = () => (typeof url === 'function' ? url() : url);
  const onTailnet = () => {
    try {
      return address !== null && new URL(page.url()).hostname === address;
    } catch {
      return false;
    }
  };
  return {
    available: async () => Boolean(keyFile) || withRpc(async call => (await call('getTailscaleStatus').catch(error => {
      if (/not found/i.test(error.message)) return {};
      throw error;
    })).loggedIn === true),
    prepare: async () => {
      if (keyFile && !fs.existsSync(keyFile)) throw new Error(`JETKVM_TAILSCALE_AUTH_KEY_FILE names ${keyFile}, which does not exist`);
      return {};
    },
    on: async () => {
      await rpc('setTailscaleConfig', { enabled: true, ...(keyFile ? { authKey: fs.readFileSync(keyFile, 'utf8').trim() } : {}) });
      const end = Date.now() + 60_000;
      let status;
      for (;;) {
        status = await rpc('getTailscaleStatus');
        if (status.running && status.self?.tailscaleIPs?.length) break;
        if (Date.now() >= end) throw new Error(`the Mini did not join the tailnet in 60 s: ${status.backendState} ${status.health?.join(' ') ?? ''}`);
        await new Promise(resolve => setTimeout(resolve, 250));
      }
      address = status.self.tailscaleIPs.find(ip => !ip.includes(':'));
      while (await path(address) === null) {
        if (Date.now() >= end) throw new Error(`this machine's Tailscale does not have ${address} 60 s after the Mini joined`);
        await new Promise(resolve => setTimeout(resolve, 250));
      }
      await page.goto(`${lan().startsWith('https:') ? 'https' : 'http'}://${address}/`, { waitUntil: 'domcontentloaded' });
    },
    off: async () => {
      if (onTailnet()) await page.goto(lan(), { waitUntil: 'domcontentloaded' });
      address = null;
      pathNow = null;
      await rpc('setTailscaleConfig', { enabled: false, ...(keyFile ? { authKey: '' } : {}) }).catch(error => {
        if (!/not found/i.test(error.message)) throw error;
      });
    },
    isOn: async () => {
      const status = await rpc('getTailscaleStatus').catch(() => null);
      return Boolean(status?.running) && onTailnet();
    },
    sample: async () => {
      const status = await rpc('getTailscaleStatus', {}, 2000).catch(() => null);
      if (address && Date.now() - pathAt >= 5000) {
        pathAt = Date.now();
        pathNow = await path(address);
      }
      return { running: status ? Boolean(status.running) : null, address, path: pathNow, onTailnet: onTailnet() };
    },
  };
}
