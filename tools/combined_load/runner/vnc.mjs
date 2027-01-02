import { VIEWERS, vncServer } from '../../integration/lib/vnc.mjs';
import { hostKeys } from './hid_times.mjs';
import { HID_KEYS } from './hosts.mjs';

export const VNC_VARIABLES = ['vncH264', 'vncJpeg', 'vncZrle'];
export const VNC_KEY_PERIOD_MS = 250;
const KEY_HELD_MS = 50;
const WORKS_MS = 3000;

// A viewer ends the page's session. The page keeps its address, which is the
// Mini's address in a VPN while one is on, and "Use Here" gives it its session
// back. Until then no switch can call the Mini through the page.
export function vncSwitch({ kind, rpc, pageUrl, watchKeys, useHere, picturePaused, videoWorks,
  serve = vncServer, now = Date.now }) {
  let server = null;
  let viewer = null;
  let keys = null;
  const close = async () => {
    clearInterval(keys?.timer);
    keys?.unwatch();
    keys = null;
    const ending = viewer;
    viewer = null;
    await ending?.close();
  };
  const press = () => {
    const { name, usage } = HID_KEYS[keys.sent++ % HID_KEYS.length];
    const pressed = viewer;
    keys.host.send(usage, now());
    pressed.key(name.charCodeAt(0), true);
    setTimeout(() => pressed.key(name.charCodeAt(0), false), KEY_HELD_MS);
  };
  return {
    prepare: async () => {
      if ((await rpc('getVNCState')).vncPassword) {
        throw new Error('the Mini has a VNC password that a run cannot put back; remove it before a run');
      }
      return {};
    },
    on: async () => {
      server = await serve({ rpc, url: pageUrl() });
      viewer = await server.connect(VIEWERS[kind], { decode: false });
      keys = { host: hostKeys(), sent: 0, lost: 0, seenAt: 0, bytes: 0, bytesAt: 0 };
      keys.unwatch = await watchKeys((usage, at) => {
        if (!keys) return;
        keys.host.report(usage, at);
        keys.seenAt = at;
      });
      keys.timer = setInterval(press, VNC_KEY_PERIOD_MS);
    },
    off: async () => {
      await close();
      if (!server) return;
      await useHere();
      await server.restore();
      server = null;
    },
    isOn: () => viewer !== null,
    works: async on => {
      if (await picturePaused()) return true;
      if (!on) return videoWorks();
      const { connected, error, encoding, bytes } = viewer.stats();
      if (!connected) return `the viewer has no connection: ${error}`;
      if (bytes > keys.bytes) Object.assign(keys, { bytes, bytesAt: now() });
      if (now() - keys.bytesAt > WORKS_MS) return 'the viewer has got no picture in the last 3 s';
      if (encoding !== kind) return `the viewer gets ${encoding} pictures, not ${kind}`;
      return now() - keys.seenAt <= WORKS_MS || 'the host has seen no key of the viewer in the last 3 s';
    },
    sample: () => {
      if (!viewer || !keys) return null;
      keys.lost += keys.host.judge(now()).length;
      const { connected, error, encoding, updates, bytes, width, height } = viewer.stats();
      return { connected, error, encoding, updates, bytes, width, height, keysSent: keys.sent, keysLost: keys.lost };
    },
  };
}
