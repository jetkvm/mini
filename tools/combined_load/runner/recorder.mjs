import dgram from 'node:dgram';
import dns from 'node:dns';
import fs from 'node:fs';
import os from 'node:os';
import { sleep } from './driver.mjs';

const SAMPLE_MS = 1000;
const SOURCE_TIMEOUT_MS = 900;

export const ALLOCATION_FAILURES = ['memoryBudget.controlAllocationFailures', 'memoryBudget.jsonAllocationFailures',
  'memoryBudget.lvglAllocationFailures', 'peerMemoryArena.allocationFailures', 'peerMemoryArena.beginFailures',
  'usbHid.uploadWrite.stagingAllocationFailures', 'ethernetRx.pbufAllocationFailures'];

export function memoryOwners(answer) {
  const rows = answer?.memoryOwners?.owners;
  if (!Array.isArray(rows)) return undefined;
  const { dropped, skipped, peakUsed, slots } = answer.memoryOwners;
  return { dropped, skipped, peakUsed, slots,
    tasks: Object.fromEntries(rows.map(([name, internal, psram, blocks, internalPeak, psramPeak]) =>
      [name, { internal, psram, blocks, internalPeak, psramPeak }])) };
}

export function memoryCounters(answer, { nowMs, answerMs } = {}) {
  const budget = answer?.memoryBudget;
  if (!budget) return null;
  const at = place => place.split('.').reduce((value, key) => value?.[key], answer);
  const number = value => (typeof value === 'number' ? value : undefined);
  return {
    ...(typeof nowMs === 'number' ? { nowMs } : {}),
    ...(typeof answerMs === 'number' ? { answerMs } : {}),
    allocationFailures: Object.fromEntries(ALLOCATION_FAILURES.map(place => [place, number(at(place))])
      .filter(([, count]) => count !== undefined)),
    videoRebuildFailures: number(budget.videoRebuildFailures),
    videoRebuildBeginDenials: number(budget.videoRebuildBeginDenials),
    uploadWriteErrors: number(answer.usbHid?.uploadWrite?.errors),
    admissionDenials: number(budget.admissionDenials),
    tlsAdmissions: Object.fromEntries((budget.tlsAdmissions ?? [])
      .map(({ owner, admitted, denied, minInternalHeadroom, minDmaHeadroom, lastInternalHeadroom, lastDmaHeadroom,
        minInternalLargest, minDmaLargest, reservedInternal, reservedDma, heldInternalMin, heldDmaMin,
        heldInternalFallMax, heldDmaFallMax, heldOverruns, heldUnderFloor }) =>
        [owner, { admitted, denied, minInternalHeadroom, minDmaHeadroom, lastInternalHeadroom, lastDmaHeadroom,
          minInternalLargest, minDmaLargest, reservedInternal, reservedDma, heldInternalMin, heldDmaMin,
          heldInternalFallMax, heldDmaFallMax, heldOverruns, heldUnderFloor }])),
    freeInternalLowWater: number(answer.internalHeapMinimum),
    freeDmaLowWater: number(answer.internalDmaHeapMinimum),
    freePsramLowWater: number(answer.psramMinimum),
    freeInternal: number(answer.internalHeapFree),
    owners: memoryOwners(answer),
  };
}

const FULL_STATS_MS = 5000;
const FULL_STATS_SLOW_MS = 500;
const FULL_STATS_LONGEST_MS = 40_000;
const FULL_STATS_NEEDS_MS = 400;
const FULL_STATS_LAST_MS = 5000;

export const pauseNow = (pauseMs, restarts) => (restarts ? FULL_STATS_MS : pauseMs);

export const fullStatsDue = (sinceMs, pauseMs) => sinceMs >= pauseMs - SAMPLE_MS / 2;

export function fullStatsPause(pauseMs, answerMs) {
  return answerMs === null || answerMs > FULL_STATS_SLOW_MS ? Math.min(pauseMs * 2, FULL_STATS_LONGEST_MS) : FULL_STATS_MS;
}

const getJson = (url, ms) => fetch(url, { signal: AbortSignal.timeout(ms) }).then(r => r.json());

export const frameTimes = (read, seen) => {
  const element = document.querySelector('video');
  if (!element?.requestVideoFrameCallback) return null;
  let watch = window.__combinedLoadFrames;
  if (watch?.element !== element) {
    watch = window.__combinedLoadFrames = { element, before: null, times: [], taken: 0, read: undefined };
    const state = watch;
    const onFrame = (now, frame) => {
      state.times.push(Math.round(frame.presentationTime * 10) / 10);
      if (state.times.length > 600) {
        state.before = state.times.shift();
        state.taken = Math.max(0, state.taken - 1);
      }
      element.requestVideoFrameCallback(onFrame);
    };
    element.requestVideoFrameCallback(onFrame);
  }
  if (read < watch.read) return null;
  if (seen === watch.read && watch.taken) {
    watch.before = watch.times[watch.taken - 1];
    watch.times.splice(0, watch.taken);
  }
  if (watch.before === null && !watch.times.length) return null;
  watch.taken = watch.times.length;
  watch.read = read;
  return { before: watch.before, times: [...watch.times], now: Math.round(performance.now() * 10) / 10 };
};

const inboundVideo = async (frames, read, seen) => {
  const pc = window.__kvmTestHooks?._getPeerConnection?.();
  if (!pc) return null;
  const peers = window.__combinedLoadPeers ??= { seen: new WeakMap(), count: 0 };
  if (!peers.seen.has(pc)) peers.seen.set(pc, `${Math.round(performance.timeOrigin)}.${++peers.count}`);
  let video = null;
  (await pc.getStats()).forEach(report => {
    if (report.type === 'inbound-rtp' && report.kind === 'video') video = { ...report };
  });
  return { connectionState: pc.connectionState, peer: peers.seen.get(pc), video, frames: frames(read, seen) };
};
const browserReport = (read, seen) => `(${inboundVideo})(${frameTimes}, ${read}, ${seen})`;

export function withLate(late, sample) {
  if (!late || !sample) return sample;
  const joined = { ...sample };
  for (const [name, list] of Object.entries(late)) {
    if (Array.isArray(list) && Array.isArray(sample[name])) joined[name] = [...list, ...sample[name]];
  }
  return joined;
}

export const routeAddress = async (host, port = 80) => {
  const target = await dns.promises.lookup(host.replace(/^\[|\]$/g, '')).catch(() => null);
  if (!target) return null;
  return new Promise(resolve => {
    const socket = dgram.createSocket(target.family === 6 ? 'udp6' : 'udp4');
    const done = address => {
      socket.close();
      resolve(address && { address, family: target.family });
    };
    socket.once('error', () => done(null));
    socket.connect(port, target.address, () => done(socket.address().address));
  });
};

const linkLocal = address => /^fe[89ab]/i.test(address) || address.startsWith('169.254.');

export async function toolLink(url, { route = routeAddress, interfaces = os.networkInterfaces,
  readFile = file => fs.readFileSync(file, 'utf8') } = {}) {
  const { hostname, port, protocol } = new URL(url);
  const from = await route(hostname, Number(port) || (protocol === 'https:' ? 443 : 80));
  const name = from && Object.entries(interfaces()).find(([, entries]) => entries.some(entry => entry.address === from.address))?.[0];
  if (!name) return null;
  const family = `IPv${from.family}`;
  return {
    name,
    read: () => {
      const count = file => {
        try {
          const value = Number(readFile(`/sys/class/net/${name}/${file}`));
          return Number.isFinite(value) ? value : undefined;
        } catch {
          return undefined;
        }
      };
      const carrier = count('carrier');
      const carrierChanges = count('carrier_changes');
      return {
        ...(carrier === undefined ? {} : { carrier: carrier === 1 }),
        ...(carrierChanges === undefined ? {} : { carrierChanges }),
        address: (interfaces()[name] ?? []).some(entry => entry.family === family && !linkLocal(entry.address)),
      };
    },
  };
}

const TASK_STACKS_TIMEOUT_MS = 10_000;

export async function taskStacksRow(url, at, fetchJson = address => fetch(address, { signal: AbortSignal.timeout(TASK_STACKS_TIMEOUT_MS) }).then(r => r.json())) {
  const start = Date.now();
  try {
    const answer = await fetchJson(new URL('/webrtc/stats?details=1', url));
    if (!Array.isArray(answer?.taskStacks)) throw new Error('the answer has no taskStacks');
    return { taskStacks: { at, askedAt: start, answerMs: Date.now() - start, details: answer.taskStackDetails ?? null, tasks: answer.taskStacks } };
  } catch (e) {
    return { taskStacks: { at, askedAt: start, error: e.message } };
  }
}

export function startRecorder(file, { page, url, switches, state, link = null, withoutFullStats = () => false, beforeRestart = () => false,
  clock = { now: Date.now, sleep }, get = getJson }) {
  const within = (promise, ms) => Promise.race([promise, clock.sleep(ms).then(() => null)]).catch(() => null);
  const stamp = sample => (sample ? { ...sample, at: clock.now() } : sample);
  const late = new Map();
  let stateChanges = 0;
  let stateBefore = null;
  const ask = (name, sw) => {
    let timedOut = false;
    const asked = stateChanges;
    const answer = Promise.resolve().then(() => sw.sample()).then(stamp);
    answer.then(value => {
      if (timedOut && value && stateChanges === asked) late.set(name, withLate(late.get(name), value));
    }, () => undefined);
    return Promise.race([answer, clock.sleep(SOURCE_TIMEOUT_MS).then(() => { timedOut = true; return null; })]).catch(() => null);
  };
  const out = fs.createWriteStream(file);
  const rows = [];
  const write = row => {
    rows.push(row);
    out.write(JSON.stringify(row) + '\n');
  };
  const record = row => write({ t: clock.now(), ...row });
  const statsUrl = new URL('/webrtc/stats?bitrate=1', url);
  const fullStatsUrl = new URL('/webrtc/stats', url);
  let fullAskedAt = 0;
  let fullPauseMs = FULL_STATS_MS;
  const fullStats = async (device, tick, current, last) => {
    const left = (last ? FULL_STATS_LAST_MS : SOURCE_TIMEOUT_MS) - (clock.now() - tick);
    if (!device && !last) return undefined;
    if (!last && early?.pending) return undefined;
    if (!last && (withoutFullStats(current) || !fullStatsDue(tick - fullAskedAt, pauseNow(fullPauseMs, beforeRestart(current))) || left < FULL_STATS_NEEDS_MS)) return undefined;
    fullAskedAt = tick;
    const start = clock.now();
    const answer = await within(get(fullStatsUrl, left), left);
    const answerMs = answer ? clock.now() - start : null;
    fullPauseMs = fullStatsPause(fullPauseMs, answerMs);
    return answer && { answer, answerMs };
  };
  let stopped = false;
  let reads = 0;   // calls of the page for its report
  let seen = 0;    // the newest of them whose answer came in time for its sample
  let restarts = false;
  let early = null;

  const sample = async last => {
    const tick = clock.now();
    const read = ++reads;
    const current = { ...state };
    const key = JSON.stringify(current);
    if (key !== stateBefore) {
      stateChanges++;
      late.clear();
      stateBefore = key;
    }
    const sampled = Object.entries(switches).filter(([name, sw]) => current[name] && sw.sample);
    const short = within(get(statsUrl, SOURCE_TIMEOUT_MS), SOURCE_TIMEOUT_MS);
    if (beforeRestart(current) && !restarts) {
      const asked = { answer: null, pending: true };
      early = asked;
      fullAskedAt = tick;
      short.then(async device => {
        const start = clock.now();
        if (device) asked.answer = await within(get(fullStatsUrl, FULL_STATS_LAST_MS), FULL_STATS_LAST_MS);
        else restarts = false;
        Object.assign(asked, { nowMs: device?.nowMs, answerMs: clock.now() - start, pending: false });
      });
      restarts = true;
    }
    if (!beforeRestart(current)) restarts = false;
    const [device, full, browser, ...samples] = await Promise.all([
      short,
      short.then(device => fullStats(device, tick, current, last)),
      within(page.evaluate(browserReport(read, seen)), SOURCE_TIMEOUT_MS),
      ...sampled.map(([name, sw]) => ask(name, sw)),
    ]);
    if (browser) seen = read;
    const loads = Object.fromEntries(sampled.map(([name], index) => {
      const sample = withLate(late.get(name), samples[index]);
      if (samples[index]) late.delete(name);
      return [name, sample];
    }));
    const load = Math.round(os.loadavg()[0] * 100) / 100;
    let counters = null;
    if (early && !early.pending && early.answer) {
      counters = memoryCounters(early.answer, { nowMs: early.nowMs, answerMs: early.answerMs });
      early = null;
    }
    counters ??= memoryCounters(full?.answer, { nowMs: device?.nowMs, answerMs: full?.answerMs });
    write({ t: tick, state: current, device, counters, browser, loads, load, ...(link ? { link: link.read() } : {}) });
    return tick;
  };
  const loop = (async () => {
    while (!stopped) {
      const tick = await sample(false);
      await clock.sleep(Math.max(0, SAMPLE_MS - (clock.now() - tick)));
    }
    await sample(true);
  })();

  return {
    record,
    rows,
    stop: async (last = async () => []) => {
      stopped = true;
      await loop;
      for (const row of await last()) record(row);
      await new Promise(resolve => out.end(resolve));
    },
  };
}
