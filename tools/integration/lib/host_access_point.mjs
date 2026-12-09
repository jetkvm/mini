// A Wi-Fi access point on the bench's Linux host, run by NetworkManager on the
// host's Wi-Fi card.
import { randomBytes } from 'node:crypto';
import { quote } from '../../combined_load/runner/hosts.mjs';
import { connectHost } from './host.mjs';
import { until } from './mini.mjs';

export async function hostAccessPoint(t, mini) {
  const host = await connectHost(mini);
  if (host.system !== 'linux') {
    t.skip(`needs a Linux host with NetworkManager; the host of this bench is ${host.system}`);
    return null;
  }
  const devices = await host.exec('nmcli -t -f DEVICE,TYPE,STATE device').catch(error => {
    if (error.status === 127) return '';
    throw error;
  });
  const card = devices.trim().split('\n').map(line => line.split(':')).find(([, type]) => type === 'wifi');
  if (!card) {
    t.skip(`needs a Wi-Fi card that NetworkManager runs on ${host.login}`);
    return null;
  }
  const [device, , state] = card;
  // The access point takes the card off its network, and the test controls the host over SSH.
  const route = await host.exec('if [ -n "$SSH_CONNECTION" ]; then ip -o route get "${SSH_CONNECTION%% *}" || true; fi');
  const control = /\bdev (\S+)/.exec(route)?.[1];
  if (!control) {
    t.skip(`cannot tell through which interface ${host.login} reaches this computer, so ${device} may carry the SSH link`);
    return null;
  }
  if (control === device) {
    t.skip(`${host.login} reaches this computer through its Wi-Fi card ${device}, which the access point would take off its network`);
    return null;
  }
  if ((await host.exec(`nmcli -t -g WIFI-PROPERTIES.AP device show ${device}`)).trim() !== 'yes') {
    t.skip(`the Wi-Fi card ${device} of ${host.login} cannot be an access point`);
    return null;
  }

  const secret = async name => {
    if (!/^[A-Z0-9_]+$/.test(name)) throw new Error(`not a variable name: ${name}`);
    return host.exec(`f=~/.config/jetkvm-e2e.env; if [ -r "$f" ]; then . "$f"; fi; printf %s "\${${name}-}"`);
  };

  // The card leaves its own network. A timer on the host deletes the access
  // point after `seconds`, also when the test process dies.
  const start = async ({ ssid, channel, seconds }) => {
    const name = `jetkvm-test-ap-${randomBytes(4).toString('hex')}`;
    const password = randomBytes(12).toString('hex');
    const since = (await host.exec('date +%s')).trim();
    await host.exec(`sudo -n systemd-run --quiet --collect --unit=${name} --on-active=${seconds} ` +
      `--timer-property=AccuracySec=1s "$(command -v nmcli)" connection delete id ${name}`);
    const connected = async () => (await host.exec(`nmcli -t -g GENERAL.STATE device show ${device}`)).startsWith('100');
    // NetworkManager puts the card back on its network once the profile is gone.
    const stop = async () => {
      await host.exec(`sudo -n systemctl stop ${name}.timer 2>/dev/null || true
if nmcli -t -g connection.id connection show id ${name} >/dev/null 2>&1; then sudo -n nmcli connection delete id ${name}; fi`);
      if (state !== 'connected') return;
      try {
        await until(connected, yes => yes, 60);
      } catch {
        await host.exec(`sudo -n nmcli --wait 45 device connect ${device}`, { timeoutMs: 60_000 });
      }
    };
    try {
      await host.exec(`sudo -n nmcli connection add type wifi ifname ${device} con-name ${name} autoconnect no ssid ${quote(ssid)} ` +
        `802-11-wireless.mode ap 802-11-wireless.band bg 802-11-wireless.channel ${channel} ` +
        `wifi-sec.key-mgmt wpa-psk wifi-sec.psk ${password} ipv4.method disabled ipv6.method disabled`);
      await host.exec(`sudo -n nmcli --wait 30 connection up id ${name}`, { timeoutMs: 45_000 });
    } catch (error) {
      await stop().catch(() => undefined);
      throw error;
    }
    // wpa_supplicant runs the access point and logs a station whose handshake
    // has another password.
    const mismatches = async () => (await host.exec(`sudo -n journalctl --no-pager -o cat -u wpa_supplicant.service ` +
      `--since @${since} | grep -F AP-STA-POSSIBLE-PSK-MISMATCH || true`)).trim().split('\n').filter(Boolean);
    return { stop, mismatches };
  };

  return { device, secret, start };
}
