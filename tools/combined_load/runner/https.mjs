// https: the Mini's own HTTPS port, and the tool's page on it. A user who
// turns "HTTPS Mode" on in the access settings opens the device page from
// https://: the page, its signaling socket and an upload then go through
// TLS, in the task that also serves the HTTP port. A list has https on in
// each of its states, so that every function of the walk runs that way.
import { sleep } from './driver.mjs';

const SELF_SIGNED = { state: { mode: 'self-signed', certificate: '', privateKey: '' } };
const DISABLED = { state: { mode: 'disabled', certificate: '', privateKey: '' } };
const notFound = error => /not found/i.test(error.message);

/**
 * The calls of the https switch, as its withRpc: use => ... runs use(rpc)
 * with the Mini's JSON-RPC.
 *
 *   page           the tool's page
 *   rpc            the Mini's JSON-RPC through the tool's page
 *   hasSession()   whether the tool's page has its session with the Mini
 *   ownRpc(use)    runs use(rpc) through a page that is open for the call only
 *
 * The tool's page carries the calls while it shows the Mini. After a load
 * its session takes a moment, so the calls wait for it: a second page would
 * take the Mini's one session away, and both would be without it. When the
 * page gets no session in sessionMs, or loses its RPC channel in the call,
 * the tool's page leaves the Mini and a page of its own carries the calls
 * from their start again; they set a state and can be made twice. The tool's
 * page then loads the Mini again, so that a switch that is done has the
 * page that its state needs.
 */
export function httpsCalls({ page, rpc, hasSession, ownRpc, wait = sleep, now = Date.now, sessionMs = 30_000 }) {
  const noChannel = error => /RPC data channel not available|has no RPC channel/.test(error.message);
  return async use => {
    if (page.url().startsWith('http')) {
      for (const end = now() + sessionMs; !(await hasSession()) && now() < end;) await wait(250);
      if (await hasSession()) {
        try {
          return await use(rpc);
        } catch (error) {
          if (!noChannel(error)) throw error;
        }
      }
      const back = page.url();
      await page.goto('about:blank');
      const result = await ownRpc(use);
      await page.goto(back, { waitUntil: 'domcontentloaded' });
      return result;
    }
    return ownRpc(use);
  };
}

/**
 * The switch of https.
 *
 *   withRpc(use)    runs use(rpc) with the Mini's JSON-RPC: through the
 *                   tool's page while it has a session, else through a page
 *                   that is open for the time of the call only
 *   portOpen()      whether the Mini's HTTPS port takes a connection
 *   trust()         makes this process accept the certificate that the port
 *                   presents (page.mjs trustCertificateOf)
 *   setSecure(on)   from where the tool's page loads the Mini from now on,
 *                   and where the tool's upload goes: the HTTPS port or the
 *                   HTTP port
 *   reload()        loads the tool's page again from there, if it shows the
 *                   Mini
 *
 * On: the Mini's TLS mode is "self-signed" (setTLSState, as the access
 * settings set it), the port is open, and the tool's page loads the Mini
 * from https://. A mode that is on already stays as it is. Off: the page
 * loads the Mini from http:// again, the mode is "disabled", and the port is
 * closed. A custom certificate stops off: the Mini does not give its key
 * back, so the tool could not store the pair again after the run.
 *
 * available(): whether the Mini's firmware has the port (its capability
 * "tls"); a run leaves a list out whose states all need a variable that is
 * not available.
 */
export function httpsSwitch({ withRpc, portOpen, trust, setSecure, reload, wait = sleep, now = Date.now }) {
  let available = null;
  let on = false;
  const port = async (open, seconds = 30) => {
    for (const end = now() + seconds * 1000; (await portOpen()) !== open;) {
      if (now() >= end) throw new Error(`the Mini's HTTPS port is ${open ? 'not open' : 'still open'} ${seconds} s after its TLS mode was set`);
      await wait(250);
    }
  };
  return {
    available: async () => (available ??= await withRpc(async rpc =>
      (await rpc('getDeviceCapabilities').catch(error => { if (notFound(error)) return []; throw error; })).includes('tls'))),
    on: async () => {
      await withRpc(async rpc => {
        if ((await rpc('getTLSState')).mode === 'disabled') await rpc('setTLSState', SELF_SIGNED, 30_000);
      });
      await port(true);
      await trust();
      on = true;
      setSecure(true);
      await reload();
    },
    off: async () => {
      // The page's session goes to the HTTP port before the HTTPS port closes.
      if (on) {
        setSecure(false);
        await reload();
      }
      await withRpc(async rpc => {
        // A firmware without the port has nothing to turn off.
        const state = await rpc('getTLSState').catch(error => { if (notFound(error)) return null; throw error; });
        if (state === null || state.mode === 'disabled') return;
        if (state.mode === 'custom') {
          throw new Error('the Mini has a custom certificate for HTTPS, which a run would remove and could not put back; ' +
            'set its HTTPS mode to Disabled or Self-signed in the access settings before a run');
        }
        await rpc('setTLSState', DISABLED, 30_000);
      });
      await port(false);
      on = false;
    },
    isOn: async () => on && await portOpen(),
  };
}
