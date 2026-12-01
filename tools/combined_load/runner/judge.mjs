#!/usr/bin/env node
// Usage: node tools/combined_load/runner/judge.mjs <recording.jsonl> [criteria.jsonc] [known-failures.jsonc]
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { beepDelayMs, levelBetween, middleTone } from './audio.mjs';
import { SETTLE_CAP_SECONDS, settledAt } from './driver.mjs';
import { hostInputAt } from './hid_times.mjs';
import { HOST_NAMES } from './hosts.mjs';
import { settingLines } from './settings.mjs';

const measures = {
  statsResponsesPerSecond: sample => (sample.device ? 1 : 0),
  deviceRestarts: (sample, previous, lastDevice) =>
    (sample.device && lastDevice ? Number(sample.device.nowMs < lastDevice.nowMs) : undefined),
  encodeMs: (sample, previous, lastDevice, last) => encodeMean(sample.device, last.device, ['pFrames'], 'pEncodeUs'),
  keyframeEncodeMs: (sample, previous, lastDevice, last) => encodeMean(sample.device, last.device, ['idrFrames'], 'idrEncodeUs'),
  encodeMaxMs: sample => longestEncodeUs(sample) / 1000 || undefined,
  encodeHandoffMs: (sample, previous, lastDevice, last) =>
    encodeMean(sample.device, last.device, ['pFrames', 'idrFrames'], 'handoffUs'),
  encodeHandoffMaxMs: sample => (longestEncodeUs(sample) > 0 ? sample.device.videoEncode.handoffMaxUs / 1000 : undefined),
  framesPerSecond: (sample, previous) => perSecond(sample, previous, 'framesDecoded',
    sample.browser?.video, previous?.browser?.video, 'timestamp'),
  frameGapMs: sample => longestFrameGap(sample.browser?.frames),
  freezeMs: (sample, previous, lastDevice, last) => {
    const stalled = video => (video?.totalFreezesDuration === undefined ? undefined
      : video.totalFreezesDuration + (video.totalPausesDuration ?? 0));
    const now = stalled(sample.browser?.video);
    const before = stalled(last.video);
    return now === undefined || before === undefined ? undefined : Math.max(0, Math.round((now - before) * 1000));
  },
  serviceVideo: sample => (sample.device ? Number(sample.device.guestVideo?.source === 'guest') : undefined),
  videoQuantizer: (sample, previous, lastDevice, last) => {
    const now = sample.browser?.video;
    const before = last.video;
    const frames = now?.framesDecoded - before?.framesDecoded;
    return frames > 0 && now.qpSum >= before.qpSum ? (now.qpSum - before.qpSum) / frames : undefined;
  },
  videoPausedByUpload: sample => (sample.device ? Number(Boolean(sample.device.videoPausedBy?.includes('upload'))) : undefined),
  keyframesPerSecond: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes) => keyframes,
  browserFramesDropped: (sample, previous, lastDevice, last) => {
    const [now, before] = sameStream(sample, last);
    return increase(now?.framesDropped, before?.framesDropped);
  },
  keyframeRequests: (sample, previous, lastDevice, last) => {
    const [now, before] = sameStream(sample, last);
    return increase(now?.pliCount, before?.pliCount);
  },
  videoStreamReplaced: (sample, previous, lastDevice, last) => {
    const now = sample.browser;
    if (!now?.video || !last.video || now.peer === undefined || now.peer !== last.peer) return undefined;
    return Number(now.video.ssrc !== last.video.ssrc || now.video.id !== last.video.id);
  },
  framesDecodedShare: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share) => share,
  serviceVideoFaults: (sample, previous, lastDevice) => grown(sample.device, lastDevice, device => device.guestVideo?.faults),
  serviceVideoSwitchFailures: (sample, previous, lastDevice) => grown(sample.device, lastDevice, device => device.guestVideo?.switchFailures),
  serviceVideoFramesDropped: (sample, previous, lastDevice) => grown(sample.device, lastDevice, device => device.guestVideo?.framesDropped),
  videoHeight: sample => sample.browser?.video?.frameHeight,
  videoPacketsLost: (sample, previous, lastDevice, last) => increase(sample.browser?.video?.packetsLost, last.video?.packetsLost),
  framesTooBig: (sample, previous, lastDevice) => grown(sample.device, lastDevice, device => device.accessUnitsOversize),
  framesSkipped: (sample, previous, lastDevice) => {
    const hdmi = device => (device.guestVideo?.source ?? 'physical') === 'physical';
    const stalled = grown(sample.device, lastDevice, device => device.accessUnitsStalled);
    if (stalled === undefined) return undefined;
    const frames = stalled + (grown(sample.device, lastDevice, device => device.guestVideo?.framesDropped) ?? 0) +
      (hdmi(sample.device) && hdmi(lastDevice) ? grown(sample.device, lastDevice, device => device.accessUnitsNoSlot) ?? 0 : 0);
    return frames / secondsBetween(sample.device, lastDevice);
  },
  mountReadBytesPerSecond: (sample, previous) => perSecond(sample, previous, 'bytesRead', mount(sample), mount(previous)),
  uploadsCorrupt: (sample, previous, lastDevice, last) => sinceMount(sample, last, 'blocksWrongFirst'),
  mountReadsCorrupt: (sample, previous, lastDevice, last) => sinceMount(sample, last, 'blocksWrongLater'),
  mountReadErrors: (sample, previous, lastDevice, last) => {
    const [name, now] = Object.entries(sample.loads ?? {}).find(([, load]) => load?.bytesRead !== undefined) ?? [];
    return increase(now?.readErrors, last.loads[name]?.readErrors);
  },
  cloudConnected: sample => (sample.loads?.cloud ? Number(sample.loads.cloud.connected) : undefined),
  tailscaleRunning: sample => {
    const load = sample.loads?.tailscale;
    if (!load || load.running === null) return undefined;
    return Number(load.running && load.onTailnet);
  },
  adoptMs: (sample, previous, lastDevice, last) => {
    const now = sample.loads?.cloud;
    return typeof now?.namePageAt === 'number' && now.namePageAt !== last.loads.cloud?.namePageAt
      ? now.namePageAt - now.adoptAt : undefined;
  },
  takeoverMs: (sample, previous, lastDevice, last) => once(sample.loads?.takeover, last.loads.takeover, 'loadAt', 'frameAt'),
  signalingOpenMs: (sample, previous, lastDevice, last) => once(sample.loads?.takeover, last.loads.takeover, 'loadAt', 'socketAt'),
  useHereMs: (sample, previous, lastDevice, last) => once(sample.loads?.takeover, last.loads.takeover, 'useHereAt', 'backAt'),
  takeoverNewConnections: (sample, previous, lastDevice, last) =>
    increase(sample.loads?.takeover?.newConnections ?? undefined, last.loads.takeover?.newConnections ?? 0),
  terminalBytesPerSecond: (sample, previous) => perSecond(sample, previous, 'bytes',
    sample.loads?.osTerminal, previous?.loads?.osTerminal),
  terminalLinesLost: (sample, previous, lastDevice, last) => eventsSince(sample.loads?.osTerminal, last.loads.osTerminal, 'breaks'),
  terminalLineMaxMs: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times) =>
    (times?.length ? Math.max(...times) : undefined),
  terminalLineP95Ms: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times, p95) => p95,
  fileBytesPerSecond: (sample, previous) => perSecond(sample, previous, 'bytesSent',
    sample.loads?.osFiles, previous?.loads?.osFiles),
  fileTransfersCorrupt: (sample, previous, lastDevice, last) => {
    const [now, before] = transfers(sample, last);
    return increase(now?.corrupt, before?.corrupt);
  },
  fileTransfersClosed: (sample, previous, lastDevice, last, held, restarting) => {
    const [now, before] = transfers(sample, last);
    return restarting ? undefined : increase(now?.closed, before?.closed);
  },
  filesFailed: (sample, previous, lastDevice, last, held, restarting) => {
    const [now, before] = transfers(sample, last);
    if (!now || !before) return undefined;
    const refused = sample.loads?.osFilesSmall ? (now.refused ?? 0) - (before.refused ?? 0) : 0;
    return Math.max(0, now.failed - before.failed + refused + (restarting ? 0 : now.broken - before.broken));
  },
  clipboardWrong: (sample, previous, lastDevice, last) =>
    eventsSince(sample.loads?.osClipboard, last.loads.osClipboard, 'ended', ([, , back]) => back !== true),
  clipboardCorrupt: (sample, previous, lastDevice, last) =>
    eventsSince(sample.loads?.osClipboard, last.loads.osClipboard, 'ended', ([, , back]) => back === false),
  clipboardMs: sample => {
    const clipboard = sample.loads?.osClipboard;
    if (!clipboard?.ended) return undefined;
    const times = clipboard.ended.filter(([, , back]) => back !== null).map(([, ms]) => ms);
    if (clipboard.runningSince !== null) times.push(clipboard.at - clipboard.runningSince);
    return times.length ? Math.max(...times) : undefined;
  },
  uploadEnded: sample => (sample.loads?.upload ? Number(Boolean(sample.loads.upload.error)) : undefined),
  uploadBytesPerSecond: (sample, previous) => perSecond(sample, previous, 'bytesSent',
    sample.loads?.upload, previous?.loads?.upload),
  keysLost: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times, p95, host) =>
    host?.keysLost,
  mouseMovesLost: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times, p95, host) =>
    host?.mouseMovesLost,
  mouseGapMs: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times, p95, host) =>
    host?.mouseGapMs,
  keyLatencyMaxMs: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times) =>
    (times?.length ? Math.max(...times) : undefined),
  keyLatencyP95Ms: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone, share, keyframes, times, p95) => p95,
  audioPausedByUpload: sample => (sample.device?.audioPausedBy ? Number(sample.device.audioPausedBy.includes('upload')) : undefined),
  audioPacketsLost: (sample, previous, lastDevice, last, held) => (held ? undefined
    : increase(sample.loads?.audio?.packetsLost, last.loads.audio?.packetsLost)),
  audioConcealedMs: (sample, previous, lastDevice, last, held) => {
    if (held) return undefined;
    const samples = increase(sample.loads?.audio?.concealedSamples, last.loads.audio?.concealedSamples);
    return samples === undefined ? undefined : samples / 48;
  },
  audioLevel: (sample, previous, lastDevice, last, held) => (held ? undefined
    : levelBetween(sample.loads?.audio, last.loads.audio)),
  audioToneHz: (sample, previous, lastDevice, last, held) => (held ? undefined : middleTone(sample.loads?.audio?.tones)),
  audioJitterBufferMs: (sample, previous, lastDevice, last, held) => {
    if (held) return undefined;
    const now = sample.loads?.audio;
    const before = last.loads.audio;
    const emitted = now?.jitterBufferEmittedCount - before?.jitterBufferEmittedCount;
    return emitted > 0 ? (now.jitterBufferDelay - before.jitterBufferDelay) / emitted * 1000 : undefined;
  },
  audioDelayMs: (sample, previous, lastDevice, last, held) => {
    const audio = sample.loads?.audio;
    if (held || !audio?.beepsAt?.length || !audio.beepClock) return undefined;
    return Math.round(Math.max(...audio.beepsAt.map(at => beepDelayMs(at, audio.beepClock))));
  },
  audioFramesDropped: (sample, previous, lastDevice) => grown(sample.device, lastDevice, device => device.audio?.droppedFrames),
  allocationFailures: (sample, previous, lastDevice, last) => {
    const each = Object.keys(sample.counters?.allocationFailures ?? {})
      .map(place => grown(sample.counters, last.counters, counters => counters.allocationFailures?.[place]))
      .filter(count => count !== undefined);
    return each.length ? each.reduce((sum, count) => sum + count, 0) : undefined;
  },
  videoRebuildFailures: (sample, previous, lastDevice, last) =>
    grown(sample.counters, last.counters, counters => counters.videoRebuildFailures),
  imageReadsRefused: (sample, previous, lastDevice, last) => grown(sample.counters, last.counters,
    counters => (counters.tlsAdmissions
      ? IMAGE_READ_OWNERS.reduce((sum, owner) => sum + (counters.tlsAdmissions[owner]?.denied ?? 0), 0) : undefined)),
  senderUpdatesRefused: (sample, previous, lastDevice, last) => grown(sample.counters, last.counters,
    counters => (counters.tlsAdmissions ? counters.tlsAdmissions['osvc-update']?.denied ?? 0 : undefined)),
  tlsHeldOverruns: (sample, previous, lastDevice, last) => grown(sample.counters, last.counters, counters => {
    if (!counters.tlsAdmissions) return undefined;
    const held = Object.values(counters.tlsAdmissions).filter(owner => owner.admitted > 0);
    if (held.some(owner => typeof owner.heldOverruns !== 'number')) return undefined;
    return held.reduce((sum, owner) => sum + owner.heldOverruns, 0);
  }),
  uploadWriteErrors: (sample, previous, lastDevice, last) =>
    grown(sample.counters, last.counters, counters => counters.uploadWriteErrors),
  freeInternalLowWater: sample => sample.counters?.freeInternalLowWater,
  freeDmaLowWater: sample => sample.counters?.freeDmaLowWater,
  freePsramLowWater: sample => sample.counters?.freePsramLowWater,
  sessionGoneSeconds: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt, gone) => gone,
  mqttVideoWrong: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt) => mqtt?.videoWrong,
  mqttSilentSeconds: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt) => mqtt?.silentSeconds,
  mqttFirstStatusSeconds: (sample, previous, lastDevice, last, held, restarting, lost, reserve, mqtt) => mqtt?.firstStatusSeconds,
  tlsReserveMin: (sample, previous, lastDevice, last, held, restarting, lost, reserve) => reserve,
  updateChecksFailed: (sample, previous, lastDevice, last) =>
    eventsSince(sample.loads?.updateCheck, last.loads.updateCheck, 'checks', ([, , error]) => error !== null),
  memoryLostBytes: (sample, previous, lastDevice, last, held, restarting, lost) => lost,
};

function tlsReserveAt(samples) {
  const reserve = new Map();
  const update = counters => counters.tlsAdmissions?.['ota-download'];
  const numbers = (...values) => values.filter(value => typeof value === 'number');
  let before = null;        // the full answer before
  let checking = false;     // updateCheck was on since then
  let reading = false;      // a HTTPS image was mounted since then
  for (const sample of samples) {
    checking ||= Boolean(sample.state.updateCheck);
    reading ||= Boolean(sample.state.httpsMountDisk);
    const now = sample.counters;
    if (!now?.tlsAdmissions) continue;
    const [to, from] = [update(now), before && update(before)];
    const restarted = before && now.nowMs < before.nowMs;
    const admitted = before ? (to?.admitted ?? 0) - (restarted ? 0 : from?.admitted ?? 0) : 0;
    if (admitted > 0 && checking && !reading) {
      const lower = (value, earlier) => (restarted || typeof earlier !== 'number' || value < earlier ? value : undefined);
      const left = numbers(to.lastInternalHeadroom, to.lastDmaHeadroom,
        ...(admitted > 1 ? [lower(to.minInternalHeadroom, from?.minInternalHeadroom), lower(to.minDmaHeadroom, from?.minDmaHeadroom)] : []));
      if (left.length) reserve.set(sample, Math.min(...left));
    }
    before = now;
    checking = Boolean(sample.state.updateCheck);
    reading = Boolean(sample.state.httpsMountDisk);
  }
  return reserve;
}

const SETTLED_BEFORE_MS = 10_000;
const SERIES_CHECKS = 5;

function memoryLostAt(samples) {
  const lost = new Map();
  const on = sample => Object.keys(sample.state).filter(name => sample.state[name]).sort().join();
  const runs = [];
  for (const sample of samples) {
    if (runs.at(-1)?.on === on(sample)) runs.at(-1).samples.push(sample);
    else runs.push({ on: on(sample), samples: [sample] });
  }
  const answers = list => list.map(sample => sample.counters).filter(counters => typeof counters?.freeInternal === 'number');
  runs.forEach((series, index) => {
    const [before, after] = [runs[index - 1], runs[index + 1]];
    const beside = ['https', 'mqtt'].filter(name => series.samples[0].state[name]).map(name => `${name},`).join('');
    if (series.on !== `${beside}updateCheck,video` || before?.on !== `${beside}video` || after?.on !== `${beside}video`) return;
    const from = answers(before.samples.filter(sample => sample.t > series.samples[0].t - SETTLED_BEFORE_MS));
    const to = answers(after.samples);
    const clock = list => list.find(sample => sample.device)?.device.nowMs;
    if (clock(after.samples) < clock(before.samples)) return;
    const settled = list => Math.max(...list.map(counters => counters.freeInternal));
    const admitted = counters => counters?.tlsAdmissions?.['ota-download']?.admitted ?? 0;
    const measured = from.length && to.length && admitted(to.at(-1)) - admitted(from.at(-1)) >= SERIES_CHECKS;
    lost.set(after.samples.at(-1), measured ? settled(from) - settled(to) : Infinity);
  });
  return lost;
}

function mqttAt(samples) {
  const values = new Map();
  let clock;               // the Mini's clock in its newest answer
  let started = 0;         // the start of the Mini's clock, from its newest answer
  let restarted = false;   // the Mini started since the beginning of the connection
  let since;               // loads.mqtt.since of the connection
  let from;                // the beginning of the Mini's connection
  let first = false;       // a status message has come since then
  for (const sample of samples) {
    const mode = sample.device;
    if (mode) {
      restarted ||= mode.nowMs < clock;
      [clock, started] = [mode.nowMs, sample.t - mode.nowMs];
    }
    const mqtt = sample.loads?.mqtt;
    if (typeof mqtt?.since !== 'number') continue;
    if (mqtt.since !== since || restarted) {
      since = mqtt.since;
      from = Math.max(since, started);
      first = false;
      restarted = false;
    }
    const value = {};
    if (!first) {
      first = mqtt.statusAt >= from;
      value.firstStatusSeconds = ((first ? mqtt.statusAt : mqtt.at) - from) / 1000;
    }
    if (mqtt.statusAt >= from) value.silentSeconds = (mqtt.at - mqtt.statusAt) / 1000;
    const said = mqtt.videoAt >= from ? mqtt.video : null;
    const switching = mode && !mode.modeValid && mode.guestVideo?.source?.startsWith('switching_');
    if (said && typeof mode?.modeValid === 'boolean' && !switching) {
      value.videoWrong = Number(said.ready !== mode.modeValid ||
        (mode.modeValid && (said.width !== mode.width || said.height !== mode.height)));
    }
    values.set(sample, value);
  }
  return values;
}

function soundHeldOffAt(samples, holdExpected = () => false) {
  const held = new Set();
  const names = sample => Boolean(sample.device?.audioPausedBy?.length);
  let before = false;      // the newest answer names a source
  let unanswered = [];     // the samples without an answer since then
  let heard;               // the browser's newest report of the sound before the sample
  for (const sample of samples) {
    const audio = sample.loads?.audio;
    const noPacket = audio && heard && audio.packetsReceived !== undefined && audio.packetsReceived === heard.packetsReceived;
    if (audio) heard = audio;
    if (!sample.device) {
      if (before || (noPacket && holdExpected(sample))) held.add(sample);
      unanswered.push(sample);
      continue;
    }
    if (names(sample) || before) for (const one of [sample, ...unanswered]) held.add(one);
    before = names(sample);
    unanswered = [];
  }
  return held;
}

const RESTART_MS = 5000;

function restartingAt(samples) {
  const restarting = new Set();
  let before = null;   // the newest answer before the sample
  for (const sample of samples) {
    if (!sample.device) continue;
    if (before && sample.device.nowMs < before.device.nowMs) {
      const from = sample.t - sample.device.nowMs - RESTART_MS;
      for (const one of samples) if (one.t >= from && one.t <= sample.t) restarting.add(one);
    }
    before = sample;
  }
  return restarting;
}

const IMAGE_READ_OWNERS = ['https-media-range', 'https-media-connect'];

function transfers(sample, last) {
  const name = sample.loads?.osFilesSmall ? 'osFilesSmall' : 'osFiles';
  return [sample.loads?.[name], last.loads[name]];
}

function sameStream(sample, last) {
  const now = sample.browser;
  const same = now?.video && last.video && now.peer !== undefined && now.peer === last.peer &&
    now.video.ssrc === last.video.ssrc && now.video.id === last.video.id;
  return same ? [now.video, last.video] : [];
}

export const KEYFRAME_SECONDS = 3;

function keyframesAt(samples) {
  const rate = new Map();
  samples.forEach((sample, index) => {
    const [now, before] = [sample.browser, samples[index - KEYFRAME_SECONDS]?.browser];
    if (!now?.video || !before?.video) return;
    if (now.peer === undefined || now.peer !== before.peer || now.video.ssrc !== before.video.ssrc || now.video.id !== before.video.id) return;
    const seconds = (now.video.timestamp - before.video.timestamp) / 1000;
    if (seconds > 0) rate.set(sample, Math.max(0, now.video.keyFramesDecoded - before.video.keyFramesDecoded) / seconds);
  });
  return rate;
}

export const DECODED_SHARE_SECONDS = 10;

function decodedShareAt(samples) {
  const share = new Map();
  samples.forEach((sample, index) => {
    const from = samples[index - DECODED_SHARE_SECONDS];
    const [now, before] = [sample.browser, from?.browser];
    if (!now?.video || !before?.video || !sample.device || !from.device) return;
    if (now.peer === undefined || now.peer !== before.peer || now.video.ssrc !== before.video.ssrc || now.video.id !== before.video.id) return;
    const sent = sample.device.accessUnitsSent - from.device.accessUnitsSent;
    const seconds = (sample.device.nowMs - from.device.nowMs) / 1000;
    const reported = (now.video.timestamp - before.video.timestamp) / 1000;
    if (!(sent > 0) || !(seconds > 0) || !(reported > 0)) return;
    share.set(sample, (now.video.framesDecoded - before.video.framesDecoded) / reported / (sent / seconds));
  });
  return share;
}

function sessionGoneAt(samples) {
  const gone = new Map();
  let seconds = 0;
  let afterRestart = false;
  let before = null;   // the Mini's newest answer
  for (const sample of samples) {
    if (sample.device && before && sample.device.nowMs < before.nowMs) afterRestart = true;
    if (sample.device) before = sample.device;
    if (sample.browser?.connectionState === 'connected') {
      seconds = 0;
      afterRestart = false;
    }
    if (afterRestart || !sample.device) continue;
    if (sample.browser?.connectionState !== 'connected') seconds++;
    gone.set(sample, seconds);
  }
  return gone;
}

const mount = sample => Object.values(sample?.loads ?? {}).find(load => load?.bytesRead !== undefined);

function sinceMount(sample, last, count) {
  const [name, now] = Object.entries(sample.loads ?? {}).find(([, load]) => load?.bytesRead !== undefined) ?? [];
  return now?.[count] === undefined ? undefined : Math.max(0, now[count] - (last.loads[name]?.[count] ?? 0));
}

function encodeMean(device, answerBefore, frames, us) {
  const now = device?.videoEncode;
  if (!now || !answerBefore) return undefined;
  const restarted = device.nowMs < answerBefore.nowMs;
  const since = name => now[name] - (restarted ? 0 : answerBefore.videoEncode?.[name]);
  const count = frames.reduce((sum, name) => sum + since(name), 0);
  const time = since(us);
  return count > 0 && time >= 0 ? time / count / 1000 : undefined;
}

function longestEncodeUs(sample) {
  const encode = sample.device?.videoEncode;
  return Math.max(encode?.pEncodeMaxUs, encode?.idrEncodeMaxUs);
}

export const KEY_PERIOD_MS = 100;
export const KEY_ANSWER_MS = 3000;
export const KEY_LOST_MS = 3000;
export const LINE_PERIOD_MS = 100;
export const LINE_ANSWER_MS = 3000;
export const MOVE_LOST_MS = 1000;

export const HOST_LINE_GRACE_MS = 300;

const moveJudgedMs = MOVE_LOST_MS + HOST_LINE_GRACE_MS;
const keyJudgedMs = 1000 + KEY_ANSWER_MS + KEY_PERIOD_MS;
const lineJudgedMs = 1000 + LINE_ANSWER_MS;
const reportsMs = { encodeMaxMs: 4000, encodeHandoffMaxMs: 4000,
  keyframesPerSecond: KEYFRAME_SECONDS * 1000, framesDecodedShare: DECODED_SHARE_SECONDS * 1000,
  keyLatencyMaxMs: keyJudgedMs, keyLatencyP95Ms: keyJudgedMs, terminalLineMaxMs: lineJudgedMs, terminalLineP95Ms: lineJudgedMs,
  keysLost: 1000 + KEY_LOST_MS, mouseMovesLost: 1000 + moveJudgedMs, mouseGapMs: 1000 + moveJudgedMs };
const TIMED = { keyLatencyMaxMs: 'key', keyLatencyP95Ms: 'key', terminalLineMaxMs: 'line', terminalLineP95Ms: 'line' };
const PERCENTILES = ['keyLatencyP95Ms', 'terminalLineP95Ms'];
const KINDS = {
  key: { one: 'key', many: 'keys', answerMs: KEY_ANSWER_MS },
  line: { one: 'line', many: 'lines', answerMs: LINE_ANSWER_MS },
};
export const percentile95 = times => [...times].sort((a, b) => a - b)[Math.ceil(times.length * 0.95) - 1];

const answeredWithin = (ms, answerMs) => (ms === null || ms > answerMs ? null : ms);

function keyTimesAt(samples) {
  return new Map(samples.map(sample => {
    const keys = (sample.loads?.hid ?? sample.loads?.slowKeys)?.keys;
    return [sample, keys ? keys.map(([, , latencyMs]) => answeredWithin(latencyMs, KEY_ANSWER_MS)) : []];
  }));
}

function connectedAt(samples) {
  const connected = new Set();
  let before = null;   // the newest report
  let missing = [];    // the samples without a report since it
  for (const sample of samples) {
    const report = sample.browser;
    if (!report) {
      missing.push(sample);
      continue;
    }
    if (report.connectionState === 'connected') {
      connected.add(sample);
      if (report.peer && before?.connectionState === 'connected' && before.peer === report.peer) missing.forEach(m => connected.add(m));
    }
    before = report;
    missing = [];
  }
  return connected;
}

function lineTimesAt(samples, restarting) {
  const connected = connectedAt(samples);
  return new Map(samples.map(sample => {
    const trips = sample.loads?.osTerminalLight?.roundTrips;
    if (!trips || restarting.has(sample) || !connected.has(sample)) return [sample, []];
    return [sample, trips.map(([, ms]) => answeredWithin(ms, LINE_ANSWER_MS))];
  }));
}
const windowed = ['keyframesPerSecond', 'framesDecodedShare'];

const conditionAtAnswer = ['serviceVideo', 'videoPausedByUpload', 'audioPausedByUpload'];

const fromAnswer = new Set(['deviceRestarts', 'encodeMs', 'keyframeEncodeMs', 'encodeMaxMs', 'encodeHandoffMs',
  'encodeHandoffMaxMs', 'serviceVideo', 'videoPausedByUpload', 'framesTooBig', 'framesSkipped', 'audioPausedByUpload',
  'audioFramesDropped']);

function answerTimes(samples) {
  const times = new Map();
  let boot = [];
  const close = () => {
    const ahead = Math.max(...boot.map(sample => sample.t - sample.device.nowMs));
    for (const sample of boot) times.set(sample, sample.device.nowMs + ahead);
    boot = [];
  };
  for (const sample of samples) {
    if (typeof sample.device?.nowMs !== 'number') continue;
    if (boot.length && sample.device.nowMs < boot.at(-1).device.nowMs) close();
    boot.push(sample);
  }
  if (boot.length) close();
  return times;
}

const once = (now, before, from, to) => (typeof now?.[to] === 'number' && typeof now[from] === 'number' && now[to] !== before?.[to]
  ? now[to] - now[from] : undefined);

const increase = (now, before) => (now === undefined || before === undefined ? undefined : Math.max(0, now - before));

const eventsSince = (now, before, list, which = () => true) =>
  (now?.[list] === undefined || before === undefined ? undefined : now[list].filter(which).length);

function longestFrameGap(frames) {
  if (!frames) return undefined;
  const times = [...(frames.before === null ? [] : [frames.before]), ...frames.times];
  if (!times.length) return undefined;
  let longest = frames.now - times.at(-1);
  for (let i = 1; i < times.length; i++) longest = Math.max(longest, times[i] - times[i - 1]);
  return Math.round(longest);
}

function grown(now, before, counter) {
  const [to, from] = [now && counter(now), before && counter(before)];
  if (to === undefined || to === null || from === undefined || from === null) return undefined;
  return now.nowMs < before.nowMs || to < from ? to : to - from;
}

function secondsBetween(now, before) {
  const ms = now.nowMs < before.nowMs ? now.nowMs : now.nowMs - before.nowMs;
  return Math.max(1, Math.round(ms / 1000));
}

function perSecond(sample, previous, name, now, before, clock = 'at') {
  if (now?.[name] === undefined) return 0;
  if (before?.[name] === undefined) return undefined;
  const seconds = ((now[clock] ?? sample.t) - (before[clock] ?? previous.t)) / 1000;
  return seconds > 0 ? Math.max(0, now[name] - before[name]) / seconds : undefined;
}

const changeName = change => `${Object.keys(change)[0]} ${Object.values(change)[0] ? 'on' : 'off'}`;
const holds = (where, state) => Object.entries(where).every(([name, value]) =>
  (typeof value === 'boolean' ? Boolean(state[name]) === value : state[name] === value));
const withinLimit = (line, value) => (line.min ?? -Infinity) <= value && value <= (line.max ?? Infinity);

function check(what, index, line, variables, keys) {
  const fail = text => { throw new Error(`${what} ${index + 1}: ${text}: ${JSON.stringify(line)}`); };
  const unknownKey = Object.keys(line).find(key => !keys.includes(key));
  if (unknownKey) fail(`unknown key "${unknownKey}"`);
  if (line.while !== undefined && (typeof line.while !== 'object' || line.while === null || Array.isArray(line.while))) {
    fail('"while" is an object of variables');
  }
  const unknown = [...Object.keys(line.while ?? {}), ...Object.keys(line.change ?? {})].find(name => !variables.includes(name));
  if (unknown) fail(`unknown variable "${unknown}"`);
  if (line.change && (Object.keys(line.change).length !== 1 || typeof Object.values(line.change)[0] !== 'boolean')) {
    fail('a change names one variable, true or false');
  }
  return fail;
}
export function expand(lines) {
  return lines.flatMap(({ andOneOf, ...line }) => {
    const whiles = andOneOf ? andOneOf.map(name => ({ ...line.while, [name]: true })) : [line.while];
    const measuresOf = Array.isArray(line.measure) ? line.measure : [line.measure];
    return whiles.flatMap(where => measuresOf.map(measure => {
      const one = { ...line };
      if (where !== undefined) one.while = where;
      if (measure !== undefined) one.measure = measure;
      return one;
    }));
  });
}
function checkLists(what, index, line) {
  const fail = text => { throw new Error(`${what} ${index + 1}: ${text}: ${JSON.stringify(line)}`); };
  if (line.andOneOf !== undefined && (!Array.isArray(line.andOneOf) || line.andOneOf.length === 0 || line.change)) {
    fail('"andOneOf" is a list of variables, beside "while"');
  }
  if (Array.isArray(line.measure) && line.measure.length === 0) fail('"measure" is an empty list');
}

const sameChange = (a, b) => Object.keys(a)[0] === Object.keys(b)[0] && Object.values(a)[0] === Object.values(b)[0];

const switchedAt = change => (typeof change.switchSeconds === 'number' ? change.startedAt + change.switchSeconds * 1000 : change.t);

function changeRule(criteria, change, state) {
  const size = line => Object.keys(line.while ?? {}).length;
  return (criteria.changeTakesAtMost ?? [])
    .filter(line => sameChange(line.change, change) && holds(line.while ?? {}, state ?? {}))
    .reduce((best, line) => (best === undefined || size(line) > size(best) ? line : best), undefined);
}

export function changeLimit(criteria, known, change, state, host) {
  const rule = changeRule(criteria, change, state);
  const entries = expand(known).filter(entry => entry.change && entry.measure === undefined &&
    (entry.host === undefined || entry.host === host) && sameChange(entry.change, change) && holds(entry.while ?? {}, state));
  const limits = [rule?.max, ...entries.map(entry => entry.max)].filter(limit => typeof limit === 'number');
  return limits.length ? Math.max(...limits) : undefined;
}

export function changeLine(row, max) {
  const seconds = `${row.seconds.toFixed(1)} s`;
  const outcome = row.error ?? (row.unfinished ? `not finished after ${seconds}: ${row.unfinished}`
    : row.unsettled ? `did not settle in ${(row.seconds - row.switchSeconds).toFixed(0)} s: ${row.unsettled}`
      : row.endedBy ? `ended by ${row.endedBy} on, off after ${seconds}`
        : `settled after ${seconds}${row.seconds > max ? `, limit ${max} s` : ''}`);
  return `${changeName(row.change)}: ${outcome}`;
}

export function validateCriteria(criteria, variables) {
  const unknownPart = Object.keys(criteria).find(key => !['everySecond', 'changeTakesAtMost'].includes(key));
  if (unknownPart) throw new Error(`criteria: unknown part "${unknownPart}"`);
  (criteria.everySecond ?? []).forEach((line, index) => checkLists('everySecond rule', index, line));
  expand(criteria.everySecond ?? []).forEach((line, index) => {
    const fail = check('everySecond rule', index, line, variables, ['while', 'measure', 'min', 'max', 'failAfterSeconds', 'windowSeconds']);
    if (!(line.measure in measures)) fail(`unknown measure "${line.measure}"`);
    if (typeof line.min !== 'number' && typeof line.max !== 'number') fail('no min or max');
    if (PERCENTILES.includes(line.measure) !== (line.windowSeconds !== undefined)) {
      fail(`"windowSeconds" belongs to a rule of ${PERCENTILES.join(' or ')}, and such a rule has it`);
    }
    if (line.windowSeconds !== undefined && !(Number.isInteger(line.windowSeconds) && line.windowSeconds >= 1)) {
      fail('"windowSeconds" is a whole number of seconds, 1 or more');
    }
  });
  (criteria.changeTakesAtMost ?? []).forEach((line, index) => {
    const fail = check('changeTakesAtMost rule', index, line, variables, ['change', 'while', 'max', 'pauses', 'pauseSeconds']);
    if (!line.change || typeof line.max !== 'number') fail('no change or max');
    if (line.pauses !== undefined && !Array.isArray(line.pauses)) fail('"pauses" is a list of measures');
    const unknown = (line.pauses ?? []).find(measure => !(measure in measures));
    if (unknown !== undefined) fail(`unknown measure "${unknown}"`);
    if (line.pauseSeconds !== undefined && (typeof line.pauseSeconds !== 'number' || line.pauseSeconds < 0 || !line.pauses)) {
      fail('"pauseSeconds" is a number of seconds, 0 or more, beside "pauses"');
    }
  });
}

export function validateKnown(known, variables) {
  known.forEach((entry, index) => checkLists('known failure', index, entry));
  expand(known).forEach((entry, index) => {
    const fail = check('known failure', index, entry, variables, ['issue', 'host', 'fails', 'change', 'while', 'min', 'max', 'measure', 'tolerateSeconds', 'recoverySeconds']);
    if (entry.fails !== undefined && entry.fails !== true) fail('"fails" is true, or the entry has no "fails"');
    if (typeof entry.issue !== 'string' || !entry.issue) fail('no issue');
    if (entry.host !== undefined && !HOST_NAMES.includes(entry.host)) fail(`"host" is one of ${HOST_NAMES.join(', ')}`);
    if (entry.change !== undefined && entry.measure === undefined) {
      if (typeof entry.max !== 'number' || entry.min !== undefined) {
        fail('an entry with "change" and no "measure" is for the time the change takes: it has "max", in seconds, and no "min"');
      }
      if (entry.tolerateSeconds !== undefined || entry.recoverySeconds !== undefined) {
        fail('an entry with "change" and no "measure" is for the time the change takes; "tolerateSeconds" and "recoverySeconds" belong to an entry with "measure"');
      }
    } else {
      const form = entry.change !== undefined ? 'an entry with "change" and "measure" is for that measure during the change: ' : '';
      if (!entry.while && !entry.change) fail('no while or change');
      if (!(entry.measure in measures)) fail(`${form}unknown measure "${entry.measure}"`);
      if (typeof entry.tolerateSeconds !== 'number') fail(`${form}no tolerateSeconds`);
      if (entry.recoverySeconds !== undefined && typeof entry.recoverySeconds !== 'number') fail(`${form}recoverySeconds is not a number`);
    }
  });
}

export const EXIT = { pass: 0, fail: 1, undecided: 1, 'known faults': 3, 'walk again': 4 };

export const BOARDS = { 'jetkvm-mini-ethernet': 'ethernet', 'jetkvm-mini-wireless': 'wifi' };

const isSample = row => 'device' in row;

const LOSS_SHOWS_FOR_MS = 5000;

function lostPackets(samples) {
  const lost = [];
  let before;
  for (const sample of samples) {
    const video = sample.browser?.video;
    const packets = increase(video?.packetsLost, before?.packetsLost);
    if (packets > 0) lost.push({ t: sample.t, packets });
    if (video) before = video;
  }
  return lost;
}

function selectLine(lines, measure, sample) {
  const applying = lines.filter(line => line.measure === measure && holds(line.while ?? {}, sample.state));
  if (applying.length === 0) return null;
  const size = line => Object.keys(line.while ?? {}).length;
  const most = Math.max(...applying.map(size));
  const best = applying.filter(line => size(line) === most);
  return best.length > 1 ? { tie: best } : { line: best[0] };
}

export function judge(rows, criteria, allKnown = [], { again = false } = {}) {
  const { seconds, ...verdict } = examine(rows, criteria, allKnown, again);
  return verdict;
}

export function secondsNotNormal(rows, criteria, allKnown = []) {
  return examine(rows, criteria, allKnown).seconds;
}

function examine(rows, criteria, allKnown, again = false) {
  const host = rows.find(row => row.run)?.run.host ?? undefined;
  const known = expand(allKnown).filter(entry => entry.host === undefined || entry.host === host);
  const changes = rows.filter(row => row.change).sort((a, b) => a.startedAt - b.startedAt);
  for (const change of changes) {
    const missing = typeof change.startedAt !== 'number' ? 'startedAt'
      : !change.error && !change.unfinished && typeof change.switchSeconds !== 'number' ? 'switchSeconds'
        : change.endedBy && typeof change.seconds !== 'number' ? 'seconds' : null;
    if (missing) throw new Error(`the recording's row of the change ${changeName(change.change)} at ${change.t} has no "${missing}"`);
  }
  const samples = rows.filter(isSample);
  const lines = expand(criteria.everySecond ?? []);
  const failures = [];
  const undecided = [];
  const knownBreaches = [];
  const cameUp = new Set();   // entries whose situation was in the recording
  const seconds = [];         // per sample: the measures that are not normal in its second
  const occurred = new Set();  // entries with "fails" whose breach an entry without it covered
  const walkAgain = [];        // changes that the recording cannot judge under these rules
  const ruleCameUp = new Set(); // rules whose state was in the recording
  const hasValue = new Set();  // measures with a value in a sample of the recording

  const reportedMs = measure => reportsMs[measure] ?? 1000;
  const answeredAt = answerTimes(samples);
  const stateAtAnswer = sample => {
    const began = changes.filter(change => change.startedAt > sample.t && change.startedAt <= answeredAt.get(sample));
    return began.length ? began.reduce((state, change) => ({ ...state, ...change.change }), sample.state) : null;
  };
  const pauses = new Map(changes.map(change => {
    const rule = changeRule(criteria, change.change, change.state);
    return [change, { measures: rule?.pauses ?? [], until: switchedAt(change) + (rule?.pauseSeconds ?? 0) * 1000 }];
  }));
  const pausesOf = change => pauses.get(change).measures;
  const pauseEnd = change => pauses.get(change).until;
  const duringItsChange = (entry, sample) => changes.some(change => sameChange(entry.change, change.change) &&
    holds(entry.while ?? {}, change.state ?? {}) && change.startedAt < sample.t &&
    sample.t - 1000 < switchedAt(change) + (entry.recoverySeconds ?? 0) * 1000);
  const ruleOf = {};      // measure -> the rule that judged it in the sample before
  const ruleSince = {};   // measure -> the time of the sample from which ruleOf has judged it
  const broken = {};      // measure -> consecutive samples outside the limit
  const reported = {};    // measure -> the current breach is in failures
  const covered = {};     // measure -> the current breach's row in knownBreaches
  const named = {};       // measure -> the current breach's row in failures, while an entry with "fails" names it
  const byMeasure = list => {
    const each = new Map();
    for (const one of list) each.set(one.measure, [...(each.get(one.measure) ?? []), one]);
    return measure => each.get(measure) ?? [];
  };
  const linesFor = byMeasure(lines);
  const knownFor = byMeasure(known);
  const lastHeld = new Map();   // entry -> the time of the last sample whose state it names
  const streak = new Map();     // entry -> consecutive samples of the breach in which it applied
  const endStreaks = measure => { for (const entry of knownFor(measure)) streak.delete(entry); };
  const endBreach = measure => {
    broken[measure] = 0;
    endStreaks(measure);
    reported[measure] = false;
    covered[measure] = null;
    named[measure] = null;
  };
  const tied = new Set();
  let previous = null;
  let lastDevice = null;
  const lastOf = {};      // measure -> the newest reports before this sample: { video, peer, device, counters, loads }
  const holdExpected = sample => selectLine(lines, 'audioPausedByUpload', sample)?.line?.min >= 1;
  const soundHeldOff = soundHeldOffAt(samples, holdExpected);
  const restarting = restartingAt(samples);
  const memoryLost = memoryLostAt(samples);
  const tlsReserve = tlsReserveAt(samples);
  const longestReportMs = Math.max(1000, ...Object.values(reportsMs));
  const mqtt = mqttAt(samples);
  const sessionGone = sessionGoneAt(samples);
  const decodedShare = decodedShareAt(samples);
  const keyframes = keyframesAt(samples);
  const hostInput = hostInputAt(samples);
  const timesOf = { key: keyTimesAt(samples), line: lineTimesAt(samples, restarting) };
  const windowOf = new Map(PERCENTILES.map(measure => [measure, []]));
  const ruleFrom = new Map();   // measure -> { line, samples }
  const windowAt = new Map(PERCENTILES.map(measure => [measure, new Map()]));
  const longestWindowMs = Math.max(0, ...lines.filter(line => line.windowSeconds).map(line => line.windowSeconds * 1000));
  const answerOf = measure => KINDS[TIMED[measure]].answerMs;
  const timesFor = (measure, sample) => timesOf[TIMED[measure]].get(sample).map(ms => ms ?? answerOf(measure));
  const percentileOf = (measure, sample, paused, line) => {
    const window = windowOf.get(measure);
    window.push({ t: sample.t, times: paused ? [] : timesOf[TIMED[measure]].get(sample), line });
    while (window.length && window[0].t <= sample.t - longestWindowMs) window.shift();
    const run = ruleFrom.get(measure);
    const count = paused ? 0 : run && run.line === line ? run.samples + 1 : 1;
    ruleFrom.set(measure, { line, samples: count });
    if (!line || count < line.windowSeconds) return undefined;
    const times = window.filter(one => one.line === line && one.t > sample.t - line.windowSeconds * 1000).flatMap(one => one.times);
    if (!times.length) return undefined;
    windowAt.get(measure).set(sample.t, times);
    return percentile95(times.map(ms => ms ?? answerOf(measure)));
  };
  for (const sample of samples) {
    const notNormal = [];
    const normal = [];
    seconds.push({ t: sample.t, notNormal, normal });
    const switching = changes.filter(change => change.startedAt < sample.t && sample.t - longestReportMs < pauseEnd(change));
    for (const [measure, f] of Object.entries(measures)) {
      const last = lastOf[measure] ??= { video: undefined, device: undefined, counters: undefined, loads: {} };
      for (const name of Object.keys(last.loads)) if (!sample.state[name]) delete last.loads[name];
      const selected = selectLine(linesFor(measure), measure, sample);
      const after = conditionAtAnswer.includes(measure) ? stateAtAnswer(sample) : null;
      const otherRuleAtAnswer = after !== null && selected?.line !== selectLine(linesFor(measure), measure, { state: after })?.line;
      const paused = switching.some(change => pausesOf(change).includes(measure) &&
        sample.t - reportedMs(measure) < pauseEnd(change));
      const times = measure in TIMED ? timesFor(measure, sample) : undefined;
      const p95 = PERCENTILES.includes(measure) ? percentileOf(measure, sample, paused, selected?.line) : undefined;
      const value = otherRuleAtAnswer ? undefined : f(sample, previous, lastDevice, last, soundHeldOff.has(sample), restarting.has(sample), memoryLost.get(sample), tlsReserve.get(sample), mqtt.get(sample), sessionGone.get(sample), decodedShare.get(sample), keyframes.get(sample), times, p95, hostInput.get(sample));
      if (value !== undefined) hasValue.add(measure);
      for (const line of linesFor(measure)) if (holds(line.while ?? {}, sample.state)) ruleCameUp.add(line);
      if (paused) {
        if (!sample.browser?.video) last.video = last.peer = undefined;
        if (!sample.device) last.device = undefined;
        if (!sample.counters) last.counters = undefined;
        for (const name of Object.keys(last.loads)) if (!sample.loads?.[name]) delete last.loads[name];
      }
      if (sample.browser?.video) {
        last.video = sample.browser.video;
        last.peer = sample.browser.peer;
      }
      if (sample.device) last.device = sample.device;
      if (sample.counters) last.counters = sample.counters;
      for (const [name, load] of Object.entries(sample.loads ?? {})) if (load) last.loads[name] = load;
      if (selected?.line !== ruleOf[measure]) {
        if (measure in ruleOf) ruleSince[measure] = sample.t;
        ruleOf[measure] = selected?.line;
        endBreach(measure);
      }
      if (paused) {
        broken[measure] = 0;
        endStreaks(measure);
        continue;
      }
      const entries = knownFor(measure);
      for (const entry of entries) {
        if (entry.change ? !duringItsChange(entry, sample) : !holds(entry.while, sample.state)) continue;
        if (!entry.change) lastHeld.set(entry, sample.t);
        cameUp.add(entry);
      }
      if (!selected) normal.push(measure);
      if (value === undefined && selected && sample.device && fromAnswer.has(measure)) endBreach(measure);
      if (value === undefined || !selected) continue;
      if (windowed.includes(measure) && sample.t - reportedMs(measure) < (ruleSince[measure] ?? -Infinity)) continue;
      if (selected.tie) {
        const key = JSON.stringify(selected.tie);
        if (!tied.has(key)) undecided.push({ t: sample.t, measure, state: sample.state, lines: selected.tie });
        tied.add(key);
        continue;
      }
      const { line } = selected;
      const applying = entries.filter(entry => (entry.change ? duringItsChange(entry, sample) : lastHeld.has(entry) &&
        sample.t - lastHeld.get(entry) <= (entry.recoverySeconds ?? 0) * 1000));
      if (withinLimit(line, value)) {
        normal.push(measure);
        endBreach(measure);
        continue;
      }
      broken[measure] = (broken[measure] ?? 0) + 1;
      for (const entry of entries) streak.set(entry, applying.includes(entry) ? (streak.get(entry) ?? 0) + 1 : 0);
      const tolerating = applying.filter(entry => streak.get(entry) <= entry.tolerateSeconds && withinLimit(entry, value));
      if (tolerating.length) normal.push(measure);
      else if (broken[measure] >= Math.max(1, line.failAfterSeconds ?? 0)) notNormal.push({ measure, value });
      if (broken[measure] <= (line.failAfterSeconds ?? 0)) continue;
      const faults = tolerating.filter(entry => entry.fails);
      if (reported[measure]) {
        const failure = named[measure];
        if (failure && faults.length === 0) {
          failure.worseThan = [...new Set([...failure.worseThan, ...failure.faults])];
          failure.faults = [];
          named[measure] = null;
        } else if (failure) {
          failure.faults = [...new Set([...failure.faults, ...faults])];
          failure.worseThan = failure.worseThan.filter(entry => !faults.includes(entry));
        }
        continue;
      }
      const lastChange = changes.filter(change => change.startedAt <= sample.t).at(-1) ?? null;
      const covering = tolerating.filter(entry => !entry.fails);
      if (covering.length) {
        if (!covered[measure]) {
          covered[measure] = { t: sample.t, entries: [], measure, value, state: sample.state, lastChange };
          knownBreaches.push(covered[measure]);
        }
        covered[measure].seconds = broken[measure];
        for (const entry of covering) if (!covered[measure].entries.includes(entry)) covered[measure].entries.push(entry);
        faults.forEach(entry => occurred.add(entry));
        continue;
      }
      reported[measure] = true;
      const failure = {
        t: sample.t, measure, value, line, state: sample.state, lastChange, faults,
        worseThan: [...new Set([...(covered[measure]?.entries ?? []), ...applying])].filter(entry => !faults.includes(entry)),
        from: sample.t - (broken[measure] - 1) * 1000,
      };
      failures.push(failure);
      named[measure] = faults.length ? failure : null;
      if (covered[measure]) knownBreaches.splice(knownBreaches.indexOf(covered[measure]), 1);
    }
    previous = sample;
    if (sample.device) lastDevice = sample.device;
  }

  const judgedChanges = [];
  const changeKnown = [];
  for (const [index, change] of changes.entries()) {
    const max = changeRule(criteria, change.change, change.state)?.max;
    if (change.error) {
      failures.push({ t: change.t, change, text: change.error, from: change.startedAt });
      continue;
    }
    const entries = known.filter(k => k.change && k.measure === undefined && sameChange(k.change, change.change) && holds(k.while ?? {}, change.state ?? {}));
    entries.forEach(entry => cameUp.add(entry));
    if (change.unfinished) {
      const limits = [max, ...entries.map(entry => entry.max)].filter(limit => typeof limit === 'number');
      const limit = limits.length ? Math.max(...limits) : undefined;
      if (again && limit > change.seconds) {
        walkAgain.push({ t: change.t, change, limit, movedOn: change.startedAt + change.seconds * 1000 });
        continue;
      }
      failures.push({ t: change.t, change, max, value: change.seconds, unfinished: change.unfinished, worseThan: entries, from: change.startedAt });
      continue;
    }
    const settled = change.endedBy ? { seconds: change.seconds } : settling(changes, index, seconds);
    if (!settled) continue;
    const { unsettled, waitedFor, ...recorded } = change;
    const judged = { ...recorded, ...settled };
    judgedChanges.push(judged);
    if (again && settled.unsettled && settled.settleEnd === 'before the next change' && !unsettled) {
      walkAgain.push({ t: change.t, change: judged, movedOn: settled.movedOn });
      continue;
    }
    if (settled.unsettled) {
      failures.push({ t: change.t, change: judged, max, value: settled.seconds, unsettled: settled.unsettled,
        settleEnd: settled.settleEnd, worseThan: entries, from: change.startedAt });
      continue;
    }
    if (max === undefined || settled.seconds <= max) continue;
    const tolerating = entries.filter(entry => settled.seconds <= entry.max);
    const covering = tolerating.filter(entry => !entry.fails);
    if (covering.length) {
      changeKnown.push({ t: change.t, entries: covering, change: judged, max, seconds: settled.seconds });
      tolerating.forEach(entry => occurred.add(entry));
    } else {
      failures.push({ t: change.t, change: judged, max, value: settled.seconds, faults: tolerating,
        worseThan: entries.filter(entry => !tolerating.includes(entry)), from: change.startedAt });
    }
  }
  knownBreaches.unshift(...changeKnown);

  const timedDetail = (measure, t, line) => {
    const kind = TIMED[measure];
    const raw = PERCENTILES.includes(measure) ? windowAt.get(measure).get(t) ?? []
      : samples.filter(sample => sample.t === t).flatMap(sample => timesOf[kind].get(sample));
    if (!raw.length) return undefined;
    const { one, many, answerMs } = KINDS[kind];
    const times = raw.map(ms => ms ?? answerMs);
    const over = times.filter(ms => ms > line.max).length;
    const unanswered = raw.filter(ms => ms === null).length;
    return `${PERCENTILES.includes(measure) ? `the last ${line.windowSeconds} s: ` : ''}${raw.length} ${raw.length === 1 ? one : many}, ` +
      `${over} over ${line.max} ms, ${unanswered} without an answer within ${answerMs / 1000} s, slowest ${Number(Math.max(...times).toFixed(1))} ms`;
  };
  for (const row of [...failures, ...knownBreaches]) {
    if (!(row.measure in TIMED)) continue;
    const line = row.line ?? selectLine(lines, row.measure, { state: row.state })?.line;
    if (line) row.detail = timedDetail(row.measure, row.t, line);
  }

  for (const row of rows.filter(row => row.senderLog)) {
    const { protocolErrors = [], error } = row.senderLog;
    if (error || protocolErrors.length) failures.push({ t: row.t, from: row.t, senderLog: row.senderLog });
  }
  failures.sort((a, b) => a.t - b.t);
  const seen = new Set([...occurred, ...knownBreaches.flatMap(k => k.entries), ...failures.flatMap(f => [...(f.worseThan ?? []), ...(f.faults ?? [])])]);
  const notOccurred = [...cameUp].filter(entry => !seen.has(entry));
  const result = failures.length ? 'fail' : undecided.length ? 'undecided' : 'pass';
  const unnamed = failures.filter(failure => !failure.faults?.length).length + (failures.length ? undecided.length : 0);
  const ended = result === 'fail' && unnamed === 0 ? 'known faults' : result;
  const outcome = walkAgain.length && ['pass', 'known faults'].includes(ended) ? 'walk again' : ended;
  const faultIssues = [...new Set(failures.flatMap(failure => (failure.faults ?? []).map(issueNumber)))].sort((a, b) => a - b);
  const highest = list => (list.length ? Math.max(...list) : undefined);
  const loads = (from, to) => samples.filter(sample => typeof sample.load === 'number' && sample.t >= from && sample.t <= to)
    .map(sample => sample.load);
  for (const failure of failures) failure.load = highest(loads(failure.from, failure.t));
  const packetsLost = lostPackets(samples);
  for (const failure of failures) {
    failure.packetsLost = packetsLost.filter(lost => lost.t >= failure.from - LOSS_SHOWS_FOR_MS && lost.t <= failure.t + LOSS_SHOWS_FOR_MS);
  }
  const load = { highest: highest(loads(-Infinity, Infinity)), cores: rows.find(row => row.run)?.run.cores };
  const link = { interface: rows.find(row => row.run)?.run.toolInterface, off: offNetwork(samples) };
  for (const failure of failures) {
    failure.offNetwork = link.off.filter(t => t >= failure.from - LINK_SHOWS_FOR_MS && t <= failure.t);
  }
  const settings = rows.find(row => row.run)?.run.settings;
  const noData = lines.filter(line => ruleCameUp.has(line) && !hasValue.has(line.measure));
  return { result, outcome, unnamed, faultIssues, failures, undecided, known: knownBreaches, notOccurred, host, load, link, settings, packetsLost,
    walkAgain, noData, changes: judgedChanges, seconds };
}

function settling(changes, index, seconds) {
  const change = changes[index];
  const name = Object.keys(change.change)[0];
  let next = index + 1;
  while (changes[next]?.endedBy === name) next++;
  const ended = changes.slice(index + 1, next);
  if (ended.some(row => row.error)) return null;
  const from = Math.max(switchedAt(change), ...ended.map(row => row.startedAt + row.seconds * 1000));
  const capAt = from + SETTLE_CAP_SECONDS * 1000;
  const nextAt = changes[next]?.startedAt ?? Infinity;
  const end = Math.min(capAt, nextAt, seconds.at(-1)?.t ?? from);
  const seen = settledAt(seconds.filter(second => second.t <= end), change.startedAt, from);
  if (seen.settledAt !== null) return { seconds: (seen.settledAt - change.startedAt) / 1000, waitedFor: seen.waitedFor };
  return {
    seconds: (end - change.startedAt) / 1000, waitedFor: seen.waitedFor,
    unsettled: seen.last ?? 'the recording has no seconds after the switch',
    settleEnd: end === capAt ? `in ${SETTLE_CAP_SECONDS} s` : end === nextAt ? 'before the next change' : 'before the recording ended',
    ...(end === nextAt && end !== capAt ? { movedOn: nextAt } : {}),
  };
}

const LINK_SHOWS_FOR_MS = 10_000;

function offNetwork(samples) {
  const off = [];
  let count;
  for (const sample of samples) {
    const link = sample.link;
    if (!link) continue;
    const changed = count !== undefined && link.carrierChanges > count;
    if (link.carrier === false || link.address === false || changed) off.push(sample.t);
    if (link.carrierChanges !== undefined) count = link.carrierChanges;
  }
  return off;
}

export function toolVersion(root) {
  const git = (...args) => execFileSync('git', ['-C', root, ...args], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] }).trim();
  try {
    return { commit: git('rev-parse', 'HEAD'), changed: git('status', '--porcelain', '--', 'tools/combined_load') !== '' };
  } catch (e) {
    return { error: e.message.split('\n')[0] };
  }
}

export function toolVersionNotes(recorded, current) {
  if (!recorded) return ['the recording does not name its tool: its first row has no "tool"'];
  const name = version => (version.commit === undefined ? `an unknown commit (${version.error})`
    : `${version.commit}${version.changed ? ' with changes in tools/combined_load that are not committed' : ''}`);
  const same = recorded.commit !== undefined && recorded.commit === current.commit && !recorded.changed && !current.changed;
  return same ? [] : [`the recording was made by the tool at ${name(recorded)}, and the judge runs at ${name(current)}`];
}

const issueNumber = entry => Number(entry.issue.match(/(\d+)\/?$/)?.[1]);

const describeState = state => Object.entries(state).filter(([, value]) => value)
  .map(([name, value]) => (value === true ? name : `${name}=${value}`)).join(' + ') || 'idle';

export function report({ result, outcome = result, unnamed, faultIssues = [], failures, undecided, known = [], notOccurred = [], host, load = {}, link = {}, settings, packetsLost = [], walkAgain = [], noData = [], toolNotes = [] }, startedAt) {
  const at = t => `${((t - startedAt) / 1000).toFixed(0)} s`;
  const out = [host === undefined
    ? 'HOST  none in the recording: no known failure with "host" applies'
    : `HOST  ${host}`];
  if (load.highest !== undefined) {
    out.push(`LOAD  ${load.highest} at most, the 1-minute load of the machine that ran the tool${load.cores ? `, which has ${load.cores} cores` : ''}`);
  }
  const spans = times => times.reduce((list, t) => {
    const last = list.at(-1);
    if (last && t - last[1] <= 1500) last[1] = t;
    else list.push([t, t]);
    return list;
  }, []).map(([from, to]) => (from === to ? at(from) : `${at(from).replace(' s', '')} to ${at(to)}`)).join(', ');
  if (link.off?.length) {
    out.push(`LINK  the machine that ran the tool was off the network at ${spans(link.off)}` +
      `${link.interface ? `: its interface ${link.interface} lost its link or its address` : ''}`);
  }
  const offNetwork = f => (f.offNetwork?.length ? [`tool machine off the network: ${spans(f.offNetwork)}`] : []);
  for (const line of settingLines(settings)) out.push(`SETTING  ${line}`);
  const lostAt = lost => lost.map(({ t, packets }) => `${packets} at ${at(t)}`).join(', ');
  if (packetsLost.length) out.push(`LOST  video packets: ${lostAt(packetsLost)}`);
  const lostNear = f => (f.packetsLost?.length ? [`video packets lost: ${lostAt(f.packetsLost)}`] : []);
  const busy = f => (load.cores && f.load > load.cores / 2 ? [`tool machine busy: load ${f.load} on ${load.cores} cores`] : []);
  const lastChange = f => (f.lastChange
    ? [`last change: ${changeName(f.lastChange.change)}, started ${((f.t - f.lastChange.startedAt) / 1000).toFixed(0)} s earlier`] : []);
  const add = (label, first, ...more) => {
    out.push(`${label}  ${first}`, ...more.map(line => `${' '.repeat(label.length)}  ${line}`));
  };
  const issues = k => [...new Set(k.entries.map(entry => entry.issue))];
  const fault = f => (f.faults?.length ? `    known fault: ${[...new Set(f.faults.map(issueNumber))].map(n => `#${n}`).join(', ')}` : '');
  const waitedFor = change => {
    const each = Object.entries(change.waitedFor ?? {})
      .map(([measure, { seconds, last }]) => `${measure} for ${seconds} s, last ${Number(last.toFixed(1))}`);
    return each.length ? [`not normal after the switch, which was done after ${change.switchSeconds.toFixed(1)} s: ${each.join('; ')}`] : [];
  };
  const detail = f => (f.detail ? ` (${f.detail})` : '');
  const took = (change, seconds) => (change.endedBy
    ? `ended by ${change.endedBy} on, off after ${seconds.toFixed(1)} s` : `settled after ${seconds.toFixed(1)} s`);
  for (const f of failures) {
    const worse = (f.worseThan ?? []).map(entry => `worse than the known failure ${entry.issue}: ${JSON.stringify(entry)}`);
    if (f.senderLog) {
      const { error, protocolErrors = [] } = f.senderLog;
      add('FAIL', error ? `the sender's log could not be read: ${error}`
        : `the sender's log has ${protocolErrors.length} ${protocolErrors.length === 1 ? 'line' : 'lines'} of a protocol error`,
      ...protocolErrors.slice(0, 5), ...(protocolErrors.length > 5 ? [`and ${protocolErrors.length - 5} more`] : []));
    } else if (f.change) {
      const limit = f.max === undefined ? '' : `, limit ${f.max} s`;
      add('FAIL', `${changeName(f.change.change)} ` +
        (f.text ? `failed: ${f.text}`
          : f.unfinished ? `was not finished after ${f.value.toFixed(1)} s${limit}: ${f.unfinished}`
            : f.unsettled ? `did not settle ${f.settleEnd}${limit}: ${f.unsettled}`
              : `${took(f.change, f.value)}${limit}`) + fault(f),
      `at ${at(f.t)} in state ${describeState(f.change.state ?? {})}`, ...waitedFor(f.change), ...lostNear(f), ...busy(f), ...offNetwork(f), ...worse);
    } else {
      add('FAIL', `${f.measure} is ${Number(f.value.toFixed(1))} for more than ${f.line.failAfterSeconds ?? 0} s${detail(f)}` + fault(f),
        `at ${at(f.t)} in state ${describeState(f.state)}`, ...lastChange(f), ...lostNear(f), ...busy(f), ...offNetwork(f), `rule: ${JSON.stringify(f.line)}`, ...worse);
    }
  }
  for (const k of known) {
    if (k.change) {
      add('KNOWN', `${changeName(k.change.change)} ${took(k.change, k.seconds)}, limit ${k.max} s`,
        `at ${at(k.t)} in state ${describeState(k.change.state ?? {})}`, ...waitedFor(k.change), ...issues(k));
    } else {
      add('KNOWN', `${k.measure} is ${Number(k.value.toFixed(1))} for ${k.seconds} s${detail(k)}`,
        `at ${at(k.t)} in state ${describeState(k.state)}`, ...lastChange(k), ...issues(k));
    }
  }
  for (const w of walkAgain) {
    add('WALK AGAIN', `${changeName(w.change.change)} ` + (w.limit === undefined
      ? 'did not settle before the next change under the current rules'
      : `was not finished after ${w.change.seconds.toFixed(1)} s, and the current limit is ${w.limit} s`) +
      `; the walk moved on at ${at(w.movedOn)}`, `at ${at(w.t)} in state ${describeState(w.change.state ?? {})}`);
  }
  for (const line of toolNotes) add('NOTE', line);
  for (const entry of notOccurred) {
    add('NOTE', 'a known failure did not occur in this run', entry.issue, JSON.stringify(entry));
  }
  for (const line of noData) {
    add('NOTE', `the recording has no data for the rule of ${line.measure}`, JSON.stringify(line));
  }
  for (const u of undecided) {
    add('UNDECIDED', `${u.measure} in state ${describeState(u.state)} at ${at(u.t)}: these rules apply equally;`,
      'add a rule that names the variables of both', ...u.lines.map(line => JSON.stringify(line)));
  }
  if (outcome === 'walk again') {
    out.push(`WALK AGAIN  ${walkAgain.length} ${walkAgain.length === 1 ? 'change' : 'changes'} that the recording cannot judge` +
      `${faultIssues.length ? `, and known faults: ${faultIssues.map(n => `#${n}`).join(', ')}` : ''}`);
  } else if (outcome === 'known faults') out.push(`FAIL  known faults only: ${faultIssues.map(n => `#${n}`).join(', ')}`);
  else if (result === 'fail' && unnamed !== undefined) {
    out.push(`FAIL  ${unnamed} ${unnamed === 1 ? 'line' : 'lines'} that no entry names${faultIssues.length ? `, and known faults: ${faultIssues.map(n => `#${n}`).join(', ')}` : ''}`);
  } else out.push(result.toUpperCase());
  return out.join('\n');
}

export const readJsonc = file => JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\s*\/\/.*$/gm, ''));

export const readRows = file => fs.readFileSync(file, 'utf8').split('\n').filter(Boolean).map(line => JSON.parse(line));

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [recording, ...files] = process.argv.slice(2);
  if (!recording) {
    console.error('usage: judge.mjs <recording.jsonl> [criteria.jsonc] [known-failures.jsonc]');
    process.exit(2);
  }
  const rows = readRows(recording);
  const directory = path.join(path.dirname(fileURLToPath(import.meta.url)), '..', rows[0]?.run?.board ?? 'ethernet');
  const [table = path.join(directory, 'criteria.jsonc'), knownFile = path.join(directory, 'known-failures.jsonc')] = files;
  const criteria = readJsonc(table);
  const known = readJsonc(knownFile);
  import('./switches.mjs').then(({ VARIABLES }) => {
    for (const [file, validate, content] of [[table, validateCriteria, criteria], [knownFile, validateKnown, known]]) {
      try {
        validate(content, VARIABLES);
      } catch (e) {
        console.error(`${file}: ${e.message}`);
        process.exit(2);
      }
    }
    const verdict = judge(rows, criteria, known, { again: true });
    const checkout = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
    const toolNotes = toolVersionNotes(rows[0]?.run?.tool, toolVersion(checkout));
    console.log(report({ ...verdict, toolNotes }, rows[0]?.t ?? 0));
    process.exit(EXIT[verdict.outcome] ?? 1);
  });
}
