export const SERVICE_VIDEO = { capture_display: '', resolution: '2560x1440', display_mode: 'extend', adaptation: '' };

export const STORED_SETTINGS = {
  streamQualityFactor: async rpc => ({
    found: await rpc('getStreamQualityFactor'),
    standard: 0,
    restore: () => rpc('setStreamQualityFactor', { factor: 0 }),
  }),
  edid: async rpc => {
    const presets = await rpc('getEDIDPresets');
    const edid = String(await rpc('getEDID')).toLowerCase();
    return { found: presets.find(preset => preset.edid.toLowerCase() === edid)?.name ?? 'custom', standard: presets[0].name };
  },
  hostDisplayIdle: async rpc => ({
    found: (await rpc('getHostDisplayIdleMode')).enabled,
    standard: false,
    restore: () => rpc('setHostDisplayIdleMode', { enabled: false }),
  }),
  videoSleepSeconds: async rpc => {
    const mode = await rpc('getVideoSleepMode');
    return {
      found: mode.duration,
      standard: -1,
      restore: mode.supported ? () => rpc('setVideoSleepMode', { duration: -1 }) : undefined,
    };
  },
  osServicesVideo: async rpc => {
    const stored = await rpc('getOsServicesSettings');
    return {
      found: { capture_display: stored.capture_display ?? '', resolution: stored.resolution, display_mode: stored.display_mode, adaptation: stored.adaptation ?? '' },
      standard: SERVICE_VIDEO,
      restore: () => rpc('setOsServicesSettings', { settings: SERVICE_VIDEO }),
    };
  },
  mouseJiggler: async rpc => ({
    found: await rpc('getJigglerState'),
    standard: false,
    restore: () => rpc('setJigglerState', { enabled: false }),
  }),
  mqtt: async rpc => ({
    found: (await rpc('getMqttSettings')).enabled,
    standard: false,
    restore: async () => rpc('setMqttSettings', { settings: { ...await rpc('getMqttSettings'), enabled: false } }),
  }),
  automaticUpdates: async rpc => ({
    found: await rpc('getAutoUpdateState'),
    standard: false,
    restore: () => rpc('setAutoUpdateState', { enabled: false }),
  }),
  wifiBand: async rpc => ({ found: (await rpc('getWifiSettings')).band, standard: 'auto' }),
};

const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);

export async function setDefaults(rpc, { settings = STORED_SETTINGS, waitMs = 10_000, sleep = ms => new Promise(resolve => setTimeout(resolve, ms)) } = {}) {
  const row = {};
  for (const [name, read] of Object.entries(settings)) {
    let stored;
    try {
      stored = await read(rpc);
    } catch (error) {
      if (!/Method not found/.test(error.message)) throw new Error(`the Mini's stored ${name} cannot be read: ${error.message}`);
      row[name] = { missing: error.message };
      continue;
    }
    if (same(stored.found, stored.standard)) {
      row[name] = { found: stored.found };
      continue;
    }
    row[name] = { found: stored.found, default: stored.standard, set: Boolean(stored.restore) };
    if (!stored.restore) continue;
    await stored.restore();
    const end = Date.now() + waitMs;
    for (;;) {
      const now = await read(rpc).catch(() => null);
      if (now && same(now.found, now.standard)) break;
      if (Date.now() >= end) throw new Error(`the Mini keeps ${name} at ${JSON.stringify(now?.found)} and does not take the default, ${JSON.stringify(stored.standard)}`);
      await sleep(250);
    }
  }
  return row;
}

export async function cdromDrive({ enumerations, mount, unmount, waitMs = 15_000, sleep = ms => new Promise(resolve => setTimeout(resolve, ms)) }) {
  const count = async () => {
    const end = Date.now() + waitMs;
    for (;;) {
      let failure;
      const now = await enumerations().catch(error => void (failure = error.message));
      if (Number.isInteger(now)) return now;
      if (Date.now() >= end) throw new Error(`the Mini does not report its count of USB enumerations (${failure ?? JSON.stringify(now)})`);
      await sleep(500);
    }
  };
  const before = await count();
  for (let round = 1; ; round++) {
    await mount();
    const mounted = await count();
    await unmount();
    const after = await count();
    if (after === mounted) return { enumerated: after > before };
    if (round === 3) throw new Error('the Mini enumerates on USB again at each unmount of the CD-ROM image before the list, so its drive is not a CD-ROM drive');
  }
}

export function settingLines(settings = {}) {
  return Object.entries(settings).filter(([, entry]) => 'default' in entry || entry.enumerated).map(([name, entry]) => (
    entry.enumerated ? `${name} did not take a CD-ROM image as a new medium on the Mini; the Mini enumerated on USB again before the list, and the drive is a CD-ROM drive now`
      : entry.set ? `${name} was ${JSON.stringify(entry.found)} on the Mini; the run set the default, ${JSON.stringify(entry.default)}`
        : `${name} is ${JSON.stringify(entry.found)} on the Mini, not the default, ${JSON.stringify(entry.default)}; the run does not change it`));
}
