import { execFile, spawn } from 'node:child_process';
import { createHash, generateKeyPairSync, randomBytes } from 'node:crypto';
import dgram from 'node:dgram';
import fs from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import { promisify } from 'node:util';
import { beepClock, hearScript, levelBetween, pageSound } from './audio.mjs';
import { blockChecksums, imageBytes } from './content.mjs';
import { sleep, until } from './driver.mjs';
import { serverCertificate, startFakeCloud } from './fake_cloud.mjs';
import { keyAnswers, moveHand, parseReport, watchKeyStates } from './hid_times.mjs';
import { HID_KEYS, hostFor, quote } from './hosts.mjs';
import { httpsCalls, httpsSwitch } from './https.mjs';
import { KEY_PERIOD_MS } from './judge.mjs';
import { mqttSwitch } from './mqtt.mjs';
import { osServicesParts } from './os_services.mjs';
import { packetLossSwitch } from './packet_loss.mjs';
import { diagnostics as readDiagnostics, pageCall, pageRpc, trustCertificateOf } from './page.mjs';
import { signDetached, testReleaseKey } from './release_signature.mjs';
import { cdromDrive, setDefaults } from './settings.mjs';
import { SOCKET_EVENTS, USE_HERE_SHOWN_MS, firstFrame, peerConnections, signalingSockets, takeoverSwitch } from './takeover.mjs';
import { tailscaleSwitch } from './tailscale.mjs';
import { vncSwitch } from './vnc.mjs';
import { wireguardSwitch } from './wireguard.mjs';

export const VARIABLES = ['https', 'video', 'tailscale', 'wireguard', 'mqtt', 'cloud', 'osServices', 'osVideo', 'osTerminal', 'osTerminalLight', 'osFiles', 'osFilesSmall', 'osClipboard', 'hid',
  'slowKeys', 'qualityChange', 'audio', 'microphone', 'camera', 'noisePicture', 'httpMountCdrom', 'httpMountDisk', 'httpsMountDisk', 'tfMountCdrom', 'tfMountDisk', 'updateCheck',
  'upload', 'hostModeChange', 'hostMode60', 'usbEmulation', 'senderRestart', 'packetLoss', 'takeover', 'vncH264', 'vncJpeg', 'vncZrle', 'ota'];
export const MOUNTS = ['httpMountCdrom', 'httpMountDisk', 'httpsMountDisk', 'tfMountCdrom', 'tfMountDisk'];

const IMAGE = imageBytes(1, 8);
const IMAGE_SUMS = blockChecksums(IMAGE);

const ANNOUNCED_VERSION = '99.0.0';
const UPDATE_SERVER = 'https://api.jetkvm.com';
const CLOUD = { apiUrl: 'https://api.jetkvm.com', appUrl: 'https://app.jetkvm.com' };
const ESP_RST_SW = 3;

function otherKey() {
  const { privateKey } = generateKeyPairSync('ed25519');
  return {
    signingFingerprint: randomBytes(20).toString('hex'),
    signingPrivateKey: privateKey.export({ format: 'der', type: 'pkcs8' }).subarray(-32).toString('hex'),
  };
}

export function readFirmware(file) {
  const bytes = fs.readFileSync(file);
  const version = bytes.subarray(48, 80).toString('utf8').replace(/\0.*$/s, '');
  const elfSha256 = bytes.subarray(176, 208).toString('hex');
  return { bytes, version, elfSha256, sha256: createHash('sha256').update(bytes).digest('hex') };
}

const TARGET_PAGE = new URL('../target_page.html', import.meta.url);

export function serve(address, firmware, offer = {}) {
  const { version = ANNOUNCED_VERSION, signature: signed = 'valid' } = offer;
  const served = { firmwareBytes: 0, firmwareDownloads: 0, pageReport: null, pageSound: false, pageNoise: false,
    pageCamera: false, pageMicrophone: false, onPageReport: null };
  const releaseKey = firmware && testReleaseKey();
  const signature = !firmware || signed === 'none' ? null
    : signed === 'empty' ? Buffer.alloc(0)
      : signed === 'other image' ? signDetached(Buffer.concat([firmware.bytes, Buffer.from([0])]), releaseKey)
        : signDetached(firmware.bytes, signed === 'other key' ? otherKey() : releaseKey);
  const page = fs.readFileSync(TARGET_PAGE);
  const soundWish = () => JSON.stringify({ sound: served.pageSound, noise: served.pageNoise,
    camera: served.pageCamera, microphone: served.pageMicrophone });
  const waiting = new Set();
  const wantSound = on => {
    served.pageSound = Boolean(on);
    for (const answer of [...waiting]) answer();
  };
  let endImageConnection = false;
  const handle = (request, response) => {
    const { pathname, searchParams } = new URL(request.url, 'http://localhost');
    const base = `${request.socket.encrypted ? 'https' : 'http'}://${address}:${request.socket.localPort}`;
    if (pathname === '/target-page') {
      response.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      response.end(page);
      return;
    }
    if (pathname === '/target-page/report' && request.method === 'POST') {
      let body = '';
      request.setEncoding('utf8');
      request.on('data', chunk => { body += chunk; });
      request.on('end', () => {
        try {
          served.pageReport = { ...JSON.parse(body), at: Date.now() };
          served.onPageReport?.(served.pageReport);
          response.writeHead(200, { 'Content-Type': 'application/json' }).end(soundWish());
        } catch {
          response.writeHead(400).end();
        }
      });
      return;
    }
    if (pathname === '/target-page/sound') {
      const answer = () => {
        clearTimeout(timer);
        waiting.delete(answer);
        if (!response.writableEnded) response.writeHead(200, { 'Content-Type': 'application/json' }).end(soundWish());
      };
      const timer = setTimeout(answer, 10_000);
      waiting.add(answer);
      response.on('close', () => {
        clearTimeout(timer);
        waiting.delete(answer);
      });
      if (searchParams.get('wanted') !== String(served.pageSound)) answer();
      return;
    }
    if (pathname === '/releases' && firmware) {
      response.writeHead(200, { 'Content-Type': 'application/json' });
      response.end(JSON.stringify({
        systemVersion: searchParams.get('systemVersion') ?? version,
        systemUrl: `${base}/jetkvm-mini.bin`, systemHash: firmware.sha256,
        ...(signature ? { systemSigUrl: `${base}/jetkvm-mini.bin.sig` } : {}),
      }));
      return;
    }
    if (pathname === '/jetkvm-mini.bin.sig' && signature) {
      response.writeHead(200, { 'Content-Type': 'application/pgp-signature', 'Content-Length': signature.length }).end(signature);
      return;
    }
    if (pathname.startsWith('/keyserver/')) {
      if (!releaseKey || pathname !== `/keyserver/${releaseKey.rootFingerprint}`) return void response.writeHead(404).end();
      response.writeHead(200, { 'Content-Type': 'application/pgp-keys', 'Content-Length': releaseKey.publicKey.length }).end(releaseKey.publicKey);
      return;
    }
    if (pathname === '/jetkvm-mini.bin' && firmware) {
      endImageConnection = true;
      served.firmwareDownloads++;
      response.on('close', () => {
        endImageConnection = false;
        served.firmwareDownloads--;
      });
      response.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': firmware.bytes.length });
      response.on('drain', () => { served.firmwareBytes = request.socket.bytesWritten; });
      response.end(firmware.bytes, () => { served.firmwareBytes = firmware.bytes.length; });
      return;
    }
    const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? '');
    const first = range ? Number(range[1]) : 0;
    const last = range?.[2] ? Math.min(Number(range[2]), IMAGE.length - 1) : IMAGE.length - 1;
    if (first > last) {
      response.writeHead(416, { 'Content-Range': `bytes */${IMAGE.length}` }).end();
      return;
    }
    response.writeHead(range ? 206 : 200, {
      'Content-Type': 'application/octet-stream', 'Accept-Ranges': 'bytes', 'Content-Length': last - first + 1,
      ...(range ? { 'Content-Range': `bytes ${first}-${last}/${IMAGE.length}` } : {}),
      ...(endImageConnection ? { Connection: 'close' } : {}),
    });
    endImageConnection = false;
    response.end(request.method === 'HEAD' ? undefined : IMAGE.subarray(first, last + 1));
  };
  const server = http.createServer(handle);
  let secure = null;
  const secureServer = () => new Promise((resolve, reject) => {
    const addresses = () => {
      const base = `https://${address}:${secure.address().port}`;
      return { base, url: `${base}/combined-load.iso` };
    };
    if (secure) return resolve(addresses());
    secure = https.createServer(serverCertificate(address), handle);
    secure.once('error', reject);
    secure.listen(0, () => resolve(addresses()));
  });
  return new Promise(resolve => server.listen(0, () => {
    const base = `http://${address}:${server.address().port}`;
    resolve({
      base, url: `${base}/combined-load.iso`, port: server.address().port, served, wantSound, secure: secureServer,
      close: () => {
        for (const answer of [...waiting]) answer();
        for (const one of [server, secure]) {
          one?.closeAllConnections();
          one?.close();
        }
      },
    });
  }));
}

export function addressTowards(host) {
  return new Promise((resolve, reject) => {
    const socket = dgram.createSocket('udp4');
    socket.once('error', reject);
    socket.connect(9, host, () => {
      const { address } = socket.address();
      socket.close();
      resolve(address);
    });
  });
}

export const SSH_OPTIONS = [
  '-o', 'UserKnownHostsFile=/dev/null', '-o', 'StrictHostKeyChecking=no', '-o', 'LogLevel=ERROR',
  '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=30', '-o', 'ServerAliveInterval=5', '-o', 'ServerAliveCountMax=3',
];

const KEY_HOLD_MS = 500;
const QUALITY_MEDIUM = 0.5;
const QUALITY_STANDING = 0;
const NOISE_COVERS = { width: 0.95, height: 0.85 };
export function noisePictureOn(report) {
  if (!report) return null;
  const { noise, width, height, screenWidth, screenHeight } = report;
  if (noise !== true) return false;
  return width >= NOISE_COVERS.width * screenWidth && height >= NOISE_COVERS.height * screenHeight ? true : null;
}
const USB_OFF_MS = 2000;
export const SLOW_KEY_PERIOD_MS = 1500;
const MOVES_PER_SECOND = 30;
const MOVE_PERIOD_MS = 1000 / MOVES_PER_SECOND;
const HAND_MOVES_MS = 1000;
const HAND_RESTS_MS = 1000;
const MOUSE_PLACES = { first: 4000, step: 24, count: 1000 };
const MOUSE_Y = 16000;

const UPLOAD_BYTES = 1024 * 1024 * 1024;
const UPLOAD_PREFIX = 'combined-load-';
const TF_IMAGE = 'combined_load_blocks.img';
const TF_IMAGE_BLOCKS = 64;
const TF_IMAGE_BYTES = TF_IMAGE_BLOCKS * 1024 * 1024;

const WATCH_BEHIND_MS = 3000;
const WATCH_GONE_MS = 30_000;

export function mediumOnHost(watch, type, remoteHost) {
  const silentMs = Date.now() - watch.at;
  if (watch.ended || silentMs >= WATCH_GONE_MS) throw new Error(`${remoteHost} does not report the Mini's drives`);
  if (silentMs >= WATCH_BEHIND_MS) return null;
  return watch.medium !== null && watch.medium.type === type;
}

const ADOPTION_MS = 30_000;

export async function adopt(page, signInPage, isNamePage, timeoutMs = ADOPTION_MS) {
  const times = { adoptAt: null, registerAt: null, registeredAt: null, namePageAt: null };
  const pathOf = address => new URL(address).pathname;
  let refuse;
  const refused = new Promise((resolve, reject) => { refuse = reject; });
  const onRequest = request => {
    if (request.isNavigationRequest() && pathOf(request.url()) === '/adopt') times.adoptAt ??= Date.now();
    else if (pathOf(request.url()) === '/cloud/register') times.registerAt ??= Date.now();
  };
  const onResponse = async response => {
    if (pathOf(response.url()) !== '/cloud/register') return;
    times.registeredAt = Date.now();
    if (response.ok()) return;
    const body = await response.text().catch(() => '');
    refuse(new Error(`the Mini did not take the adoption: HTTP ${response.status()} ${body.slice(0, 200)}`.trimEnd()));
  };
  page.on('request', onRequest);
  page.on('response', onResponse);
  try {
    const end = Date.now() + timeoutMs;
    const arrival = (async () => {
      await page.goto(signInPage, { waitUntil: 'commit', timeout: timeoutMs });
      await page.waitForURL(address => isNamePage(address.pathname), { waitUntil: 'commit', timeout: Math.max(1, end - Date.now()) });
      times.namePageAt = Date.now();
    })().catch(error => {
      throw new Error(`the browser did not get from the cloud's sign-in page to its name page; it is at ${page.url()}: ${error.message.split('\n')[0]}`);
    });
    arrival.catch(() => undefined);
    refused.catch(() => undefined);
    await Promise.race([arrival, refused]);
  } finally {
    page.off('request', onRequest);
    page.off('response', onResponse);
  }
  if (times.adoptAt === null || times.registeredAt === null) {
    throw new Error(`the browser is at the cloud's name page, ${page.url()}, without ` +
      (times.adoptAt === null ? 'a request for the Mini\'s /adopt page' : 'an answer of the Mini to the registration'));
  }
  return times;
}

const AUDIO_HEARD_LEVEL = 0.001;
const CAMERA_WORKS_FPS = 5;
const MICROPHONE_WORKS_LEVEL = 0.02;

export const RELEASES_URL = 'https://os-services.jetkvm.com';

export function senderOverride(env) {
  const { JETKVM_SENDER_URL: url, JETKVM_SENDER_SHA256: sum } = env;
  if (!url && !sum) return null;
  if (!url || !sum) throw new Error('JETKVM_SENDER_URL and JETKVM_SENDER_SHA256 go together: set both for a sender of your own, or neither for the newest release');
  if (!/^[0-9a-f]{64}$/i.test(sum)) throw new Error(`JETKVM_SENDER_SHA256 must be the 64 hex digits of the package's SHA-256, not "${sum}"`);
  let parsed;
  try {
    parsed = new URL(url);
  } catch {
    throw new Error(`JETKVM_SENDER_URL is not a URL: "${url}"`);
  }
  const file = decodeURIComponent(parsed.pathname.split('/').pop());
  if (!/^https?:$/.test(parsed.protocol) || !file) throw new Error(`JETKVM_SENDER_URL must be an http or https URL of the package file, not "${url}"`);
  if (!/^[\w.+-]+$/.test(file)) throw new Error(`the file name in JETKVM_SENDER_URL may have only letters, digits and . _ + -, not "${file}"`);
  return { url, sha256: sum.toLowerCase(), file };
}

export function checkSenderType(sender, host, remoteHost) {
  if (sender && !sender.file.endsWith(host.senderSuffix)) {
    throw new Error(`JETKVM_SENDER_URL names ${sender.file}, but ${remoteHost} installs a ${host.senderPackage} package, a file whose name ends in ${host.senderSuffix}`);
  }
}

export async function senderToInstall(sender, host, releases) {
  if (sender) {
    const { origin, pathname } = new URL(sender.url);
    return { ...sender, recorded: `custom ${sender.sha256.slice(0, 12)} ${origin}${pathname}` };
  }
  const release = (await releases()).releases.at(-1);
  const found = release.packages[host.senderPackage];
  if (!found) throw new Error(`release ${release.version} of the sender has no package ${host.senderPackage}`);
  return { url: `${RELEASES_URL}/${found.path}`, sha256: found.sha256, file: found.path.split('/').pop(), recorded: release.version };
}

const UPDATE_CHECK_PAUSE_MS = 15_000;
const UPDATE_CHECK_SERIES_PAUSE_MS = 5000;

export function updateCheckSwitch(check, pauseMs = () => UPDATE_CHECK_PAUSE_MS) {
  let checks = null;
  return {
    on: async () => {
      const current = { answered: 0, failed: 0, error: null, stopped: false, ended: [] };
      checks = current;
      (async () => {
        while (!current.stopped) {
          const startedAt = Date.now();
          await check().then(() => {
            current.answered++;
            current.ended.push([startedAt, Date.now() - startedAt, null]);
          }, error => {
            current.failed++;
            current.error = error.message;
            current.ended.push([startedAt, Date.now() - startedAt, error.message]);
          });
          const pause = pauseMs();
          for (const end = Date.now() + pause; !current.stopped && Date.now() < end;) await sleep(Math.min(250, pause));
        }
      })();
    },
    off: async () => {
      if (checks) checks.stopped = true;
      checks = null;
    },
    isOn: () => checks !== null,
    works: on => !on || checks.answered > 0 ||
      (checks.error ? `the Mini has answered no update check: ${checks.error}` : 'the Mini has answered no update check'),
    sample: () => checks && { answered: checks.answered, failed: checks.failed, error: checks.error, checks: checks.ended.splice(0) },
  };
}

const OTHER_SIZE = { width: 1280, height: 720 };
const MODE_60 = { ...OTHER_SIZE, hz: 60 };

export function parseSize(output) {
  const [width, height, hz] = output.trim().split(/\s+/).map(Number);
  if (!(width > 0 && height > 0 && hz > 0)) throw new Error(`the host did not print its display mode: "${output.trim()}"`);
  return { width, height, hz };
}

export function otherMode(from) {
  if (from.width === OTHER_SIZE.width && from.height === OTHER_SIZE.height) {
    throw new Error(`the host's display is at ${from.width}x${from.height}, the mode that hostModeChange sets; give it another mode or run with --without=hostModeChange`);
  }
  return { from, to: OTHER_SIZE };
}

export async function createSwitches({ page, url, remoteHost, firmwareFile, cloudKeysUrl, plainCloud = false, sender = null, tailscaleKeyFile }) {
  const firmware = firmwareFile ? readFirmware(firmwareFile) : null;
  const image = await serve(await addressTowards(new URL(url).hostname), firmware);
  const run = promisify(execFile);
  const onHost = command => [...SSH_OPTIONS, remoteHost, `sh -c ${quote(command)}`];
  const hostExec = async (command, timeoutMs = 30_000) => {
    try {
      return (await run('ssh', onHost(command), { timeout: timeoutMs })).stdout;
    } catch (e) {
      throw new Error(`${remoteHost}: ${e.stderr?.trim() || e.message}`);
    }
  };
  const host = hostFor(await hostExec('uname -s'));
  checkSenderType(sender, host, remoteHost);

  const pageAddress = await addressTowards(remoteHost.split('@').pop()).catch(() => new URL(image.base).hostname);
  const pageUrl = `http://${pageAddress}:${image.port}/target-page`;
  const pageShown = () => {
    const report = image.served.pageReport;
    return report && Date.now() - report.at < 3000 && report.framesPerSecond > 0 ? report : null;
  };
  const showPage = async () => {
    let report = pageShown();
    if (!report) {
      await hostExec(host.openPage(pageUrl), 60_000);
      image.served.pageReport = null;
      await until(() => (report = pageShown())?.seconds >= 2, 30_000,
        `${remoteHost} does not show the target page ${pageUrl} 30 s after its browser started`);
    }
    const { width, height, pictureWidth, pictureHeight, framesPerSecond, audioOutput } = report;
    if (width < pictureWidth || height < pictureHeight) {
      throw new Error(`the window of the target page is ${width}x${height} on ${remoteHost}, and its moving part is ${pictureWidth}x${pictureHeight}`);
    }
    return { targetPage: { width, height, framesPerSecond, audioOutput } };
  };

  const pageNow = () => {
    const report = image.served.pageReport;
    return report && Date.now() - report.at < 3000 ? report : null;
  };
  const sound = pageSound({ want: image.wantSound, playing: () => pageNow()?.sound ?? null });

  const rpc = pageRpc(page);
  let secure = false;
  const httpsUrl = Object.assign(new URL(url), { protocol: 'https:', port: '' }).href;
  const miniUrl = () => (secure ? httpsUrl : url);
  await page.addInitScript(watchKeyStates, KEY_HOLD_MS);
  // The browser's voice processing takes the fake microphone's steady tone for noise and removes it.
  await page.addInitScript(() => {
    const open = navigator.mediaDevices?.getUserMedia?.bind(navigator.mediaDevices);
    if (!open) return;
    navigator.mediaDevices.getUserMedia = constraints => open(constraints?.audio ? { ...constraints, audio: {
      ...(typeof constraints.audio === 'object' ? constraints.audio : {}),
      echoCancellation: false, noiseSuppression: false, autoGainControl: false,
    } } : constraints);
  });

  const stats = () => fetch(new URL('/webrtc/stats?bitrate=1', url), { signal: AbortSignal.timeout(3000) })
    .then(response => response.json()).catch(() => null);

  const videoSource = async () => {
    const now = await stats();
    return now && (now.guestVideo?.source ?? 'physical');
  };

  let cdrom = null;
  let cdromAt = 0;
  let watchEnded = false;
  let readAt = 0;
  let mounted = null;
  let pending = '';
  const watch = spawn('ssh', onHost(host.watchMedia), { stdio: ['ignore', 'pipe', 'ignore'] });
  watch.stdout.setEncoding('utf8');
  watch.stdout.on('data', chunk => {
    const lines = (pending + chunk).split('\n');
    pending = lines.pop();
    for (const line of lines) {
      const fields = line.trim().split(/\s+/);
      const now = fields[0] === 'none' ? null : host.medium(fields);
      if (now && cdrom && now.device === cdrom.device && now.bytesRead > cdrom.bytesRead) readAt = Date.now();
      cdrom = now;
      cdromAt = Date.now();
    }
  });
  watch.on('close', () => { watchEnded = true; });
  const hostReports = () => Date.now() - cdromAt < WATCH_BEHIND_MS;

  const newKeys = () => ({ sent: 0, received: 0, unanswered: 0, latencyMaxMs: null,
    mouseSent: 0, mouseReceived: 0, tickLagMaxMs: null });
  const keys = newKeys();
  const sends = [];
  const keySends = [];
  const moveSends = [];
  const reports = [];
  const keep = (list, entry) => {
    list.push(entry);
    if (list.length > 2000) list.shift();
  };
  let tickAt = 0;
  let answers = keyAnswers();
  let keyTimer = null;
  let devTools = null;
  const loss = packetLossSwitch({
    emulate: async conditions => {
      devTools ??= await page.context().newCDPSession(page);
      await devTools.send('Network.emulateNetworkConditions', conditions);
    },
    video: () => videoCounts(),
  });
  let keyWatch = null;
  let keyWatchAt = 0;
  let keyReceivedAt = 0;
  const keyListeners = new Set();
  let pressing = false;
  const watchKeys = () => {
    keyWatch = spawn('ssh', onHost(host.watchKeys), { stdio: ['ignore', 'pipe', 'ignore'] });
    keyWatch.stdout.setEncoding('utf8');
    let rest = '';
    keyWatch.stdout.on('data', chunk => {
      keyWatchAt = Date.now();
      const lines = (rest + chunk).split('\n');
      rest = lines.pop();
      for (const line of lines) {
        const report = parseReport(line, keyWatchAt);
        if (!report) continue;
        keep(reports, report);
        const [what] = report;
        if (what.startsWith('p')) {
          keys.received++;
          keyReceivedAt = keyWatchAt;
          for (const listener of keyListeners) listener(Number(what.slice(1)), keyWatchAt);
        } else if (what.startsWith('m')) {
          keys.mouseReceived++;
        }
      }
    });
  };
  const keysWatched = async () => {
    if (!keyWatch) watchKeys();
    const start = Date.now();
    while (Date.now() - keyWatchAt > 2000) {
      if (Date.now() - start > 10_000) throw new Error(`${remoteHost} does not report its key presses`);
      await new Promise(resolve => setTimeout(resolve, 100));
    }
  };
  const startMouse = () => page.evaluate(moveHand, [MOVE_PERIOD_MS, HAND_MOVES_MS, HAND_RESTS_MS, MOUSE_PLACES, MOUSE_Y]);
  const click = (usage, takeMoves) => page.evaluate(([usage, takeMoves]) => {
    const at = usage === null ? null : window.__combinedLoadKeys.press(usage);
    return { at, states: window.__combinedLoadKeyStates?.splice(0) ?? [], moved: (takeMoves && window.__combinedLoadMouse?.take()) || [] };
  }, [usage, takeMoves]).catch(() => ({ at: null, states: [], moved: [] }));
  const releaseKeys = () => page.evaluate(() => window.__combinedLoadKeys?.releaseAll()).catch(() => undefined);
  const slow = { timer: null, answers: keyAnswers(), clickedAt: 0, ticking: false, sent: 0, unanswered: 0, latencyMaxMs: null, answered: 0, judged: [] };
  const toAnswers = states => {
    answers.states(states);
    slow.answers.states(states);
  };
  const judgeKeys = now => {
    const judged = answers.judge(now);
    for (const key of judged) {
      keep(keySends, key);
      if (key[2] === null) keys.unanswered++;
      else keys.latencyMaxMs = Math.max(keys.latencyMaxMs ?? 0, key[2]);
    }
  };
  const judgeSlowKeys = now => {
    for (const key of slow.answers.judge(now)) {
      keep(slow.judged, key);
      const latencyMs = key[2];
      if (latencyMs === null) slow.unanswered++;
      else {
        slow.answered++;
        slow.latencyMaxMs = Math.max(slow.latencyMaxMs ?? 0, latencyMs);
      }
    }
  };
  const slowTick = async () => {
    if (slow.ticking) return;
    slow.ticking = true;
    const due = Date.now() - slow.clickedAt >= SLOW_KEY_PERIOD_MS - KEY_PERIOD_MS / 2;
    const usage = due ? HID_KEYS[slow.sent % HID_KEYS.length].usage : null;
    if (due) {
      slow.clickedAt = Date.now();
      slow.sent++;
    }
    const { at, states } = await click(usage, false);
    slow.ticking = false;
    if (due) slow.answers.send(usage, at ?? slow.clickedAt);
    toAnswers(states);
    judgeSlowKeys(Date.now());
  };
  const keyTick = async () => {
    const lag = Date.now() - tickAt - KEY_PERIOD_MS;
    if (tickAt) keys.tickLagMaxMs = Math.max(keys.tickLagMaxMs ?? 0, lag);
    tickAt = Date.now();
    if (pressing) return;
    pressing = true;
    const { usage } = HID_KEYS[keys.sent % HID_KEYS.length];
    keys.sent++;
    keep(sends, [usage, tickAt]);
    const { at, states, moved } = await click(usage, true);
    pressing = false;
    answers.send(usage, at ?? tickAt);
    toAnswers(states);
    judgeKeys(Date.now());
    keys.mouseSent += moved.length;
    for (const move of moved) keep(moveSends, move);
  };

  let upload = null;
  const removeUploads = async () => {
    const list = () => rpc('listStorageFiles');
    const noCard = error => { if (/storage unavailable/.test(error.message)) return { files: [] }; throw error; };
    const { files } = await list().catch(list).catch(list).catch(noCard);
    for (const { filename } of files.filter(file => file.filename.startsWith(UPLOAD_PREFIX))) {
      await rpc('deleteStorageFile', { filename }).catch(() => undefined);
    }
  };

  const videoCounts = () => page.evaluate(async () => {
    const pc = window.__kvmTestHooks?._getPeerConnection?.();
    let counts = null;
    (await pc?.getStats())?.forEach(report => {
      if (report.type === 'inbound-rtp' && report.kind === 'video') {
        counts = { framesDecoded: report.framesDecoded, packetsLost: report.packetsLost, nackCount: report.nackCount };
      }
    });
    return counts;
  }).catch(() => null);
  const framesDecoded = async () => (await videoCounts())?.framesDecoded ?? null;
  let frameHistory = [];

  const switches = {
    video: {
      on: () => page.goto(miniUrl(), { waitUntil: 'domcontentloaded' }),
      off: () => page.goto('about:blank'),
      isOn: () => page.evaluate(() => Boolean(window.__kvmTestHooks?.isWebRTCConnected?.() &&
        window.__kvmTestHooks?.isVideoStreamActive?.())).catch(() => false),
      works: async on => {
        if (!on) return true;
        const frames = await framesDecoded();
        const now = Date.now();
        frameHistory = frameHistory.filter(entry => now - entry.t < 1300);
        const before = frameHistory.find(entry => now - entry.t >= 1000);
        frameHistory.push({ t: now, frames });
        if (frames === null || before === undefined || before.frames === null) return 'the browser has no count of decoded frames for the last second';
        const rate = (frames - before.frames) / ((now - before.t) / 1000);
        return rate >= 25 || `the browser decoded ${rate.toFixed(0)} frames in the last second, and 25 make it work`;
      },
    },

    osServices: {
      prepare: async () => {
        const { recorded, ...install } = await senderToInstall(sender, host, async () =>
          (await fetch(`${RELEASES_URL}/releases.json`, { signal: AbortSignal.timeout(30_000) })).json());
        const fingerprint = (await rpc('getVideoState')).osServices?.fingerprint;
        if (!fingerprint) throw new Error('the Mini reports no OS Services key');
        await hostExec(host.installSender({ ...install, fingerprint }), 600_000);
        return { osServicesSender: recorded };
      },
      on: async () => {
        await rpc('setOsServicesSettings', { settings: {
          video_enabled: false, terminal_enabled: true, files_enabled: true, clipboard_enabled: true,
        } });
        await hostExec(host.startSender);
      },
      off: () => hostExec(host.stopSender),
      isOn: async () => (await rpc('getVideoState')).osServices?.connected === true,
      works: async on => {
        if (!on) return true;
        const state = await rpc('getVideoState');
        return state.guestTerminal === true && state.guestFile?.receive === true;
      },
    },

    osVideo: {
      on: async () => {
        await rpc('setOsServicesSettings', { settings: { video_enabled: false } });
        await rpc('setOsServicesSettings', { settings: { video_enabled: true } });
      },
      off: () => rpc('setOsServicesSettings', { settings: { video_enabled: false } }),
      isOn: async () => ({ guest: true, physical: false })[await videoSource()],
      works: () => switches.video.works(true),
    },

    ...osServicesParts({ page, call: pageCall(page), hostExec, host }),

    hid: {
      on: async () => {
        await keysWatched();
        Object.assign(keys, newKeys());
        sends.length = 0;
        keySends.length = 0;
        moveSends.length = 0;
        reports.length = 0;
        tickAt = 0;
        answers = keyAnswers();
        await startMouse();
        keyTimer = setInterval(keyTick, KEY_PERIOD_MS);
      },
      off: async () => {
        clearInterval(keyTimer);
        keyTimer = null;
        await page.evaluate(() => window.__combinedLoadMouse?.stop()).catch(() => undefined);
        await releaseKeys();
      },
      isOn: () => keyTimer !== null,
      works: on => !on || (Date.now() - keyReceivedAt < 500 && keys.mouseReceived > 0),
      sample: () => {
        judgeKeys(Date.now());
        const sample = { ...keys, sends: sends.splice(0), keys: keySends.splice(0), moves: moveSends.splice(0), reports: reports.splice(0) };
        keys.latencyMaxMs = null;
        keys.tickLagMaxMs = null;
        return sample;
      },
    },

    slowKeys: {
      on: async () => {
        Object.assign(slow, { answers: keyAnswers(), clickedAt: 0, sent: 0, unanswered: 0, latencyMaxMs: null, answered: 0, judged: [] });
        slow.timer = setInterval(slowTick, KEY_PERIOD_MS);
        slowTick();
      },
      off: async () => {
        clearInterval(slow.timer);
        slow.timer = null;
        await releaseKeys();
      },
      isOn: () => slow.timer !== null,
      works: async on => {
        if (!on) return true;
        await slowTick();
        return slow.answered > 0;
      },
      sample: () => {
        judgeSlowKeys(Date.now());
        const sample = { sent: slow.sent, unanswered: slow.unanswered, latencyMaxMs: slow.latencyMaxMs, keys: slow.judged.splice(0) };
        slow.latencyMaxMs = null;
        return sample;
      },
    },

  };

  const postUpload = (uploadId, bytes, onRequest = () => {}, content = null) => new Promise((resolve, reject) => {
    const target = new URL(`/storage/upload?uploadId=${encodeURIComponent(uploadId)}`, miniUrl());
    const request = (target.protocol === 'https:' ? https : http).request(target, {
      method: 'POST', headers: { 'Content-Type': 'application/octet-stream', 'Content-Length': bytes },
    });
    onRequest(request);
    request.on('error', reject);
    request.on('response', response => {
      response.resume();
      response.on('end', () => resolve(response.statusCode));
    });
    const chunk = Buffer.alloc(64 * 1024, 'combined-load ');
    let queued = 0;
    const write = () => {
      while (queued < bytes && !request.destroyed) {
        const length = Math.min(chunk.length, bytes - queued);
        const part = content ? content.subarray(queued, queued + length) : chunk.subarray(0, length);
        queued += part.length;
        if (!request.write(part)) {
          request.once('drain', write);
          return;
        }
      }
      if (queued >= bytes) request.end();
    };
    write();
  });

  const kept = out => out.trim().replace(/\s+/g, ', ');
  const stopReading = async (then = 'true') => {
    if (!host.releaseMedia) {
      await hostExec(`(${host.stopReader}); ${then}`);
      return '';
    }
    return kept(await hostExec(`(${host.stopReader}); ${then}; ${host.releaseMedia}`));
  };
  const tf = { sums: null, forget: true };
  const enumerateAgain = async before => {
    await rpc('mountWithHTTP', { url: image.url, mode: 'Disk' }, 60_000);
    await until(() => hostReports() && cdrom?.type === 'disk', 30_000,
      `${remoteHost} keeps ${before} of the Mini without a medium, and has no disk 30 s after a new mount`);
    let still = before;
    await until(async () => !(still = kept(await hostExec(host.releaseMedia))), 30_000,
      () => `${remoteHost} keeps ${still} of the Mini without a medium, also after a new mount`);
    await rpc('unmountImage', {}, 30_000).catch(() => undefined);
  };

  const mountSwitch = (name, type, mount, prepare, onCard = false) => ({
    prepare: async () => {
      if (host.canRead) await hostExec(host.canRead);
      return prepare?.();
    },
    on: async () => {
      const expect = onCard
        ? host.expectBlocks(tf.sums ?? [], { firstReads: true, forget: tf.forget })
        : host.expectBlocks(IMAGE_SUMS);
      if (onCard) tf.forget = false;
      await stopReading(expect);
      await sound.offUsb(async () => {
        await rpc('unmountImage').catch(() => undefined);
        await mount();
      });
      mounted = name;
      await hostExec(host.startReader);
    },
    off: async () => {
      const stillThere = await stopReading();
      await sound.offUsb(async () => {
        await rpc('unmountImage', {}, 30_000).catch(() => undefined);
        if (stillThere) await enumerateAgain(stillThere);
      });
      if (mounted === name) mounted = null;
    },
    isOn: async () => {
      const there = mediumOnHost({ medium: cdrom, at: cdromAt, ended: watchEnded }, type, remoteHost);
      return there === null ? null : there && (mounted === name || mounted === null);
    },
    works: on => !on || Date.now() - readAt < 3000,
    sample: () => {
      if (!hostReports() || !cdrom) return null;
      const { bytesRead, blocksChecked, blocksWrongFirst, blocksWrongLater, readErrors } = cdrom;
      return { bytesRead, blocksChecked, blocksWrongFirst, blocksWrongLater, ...(readErrors === undefined ? {} : { readErrors }) };
    },
  });

  let tfUpload = null;
  const tfImage = () => (tfUpload ??= (async () => {
    for (const filename of [TF_IMAGE, `${TF_IMAGE}.incomplete`]) await rpc('deleteStorageFile', { filename }).catch(() => undefined);
    const image = imageBytes(Math.floor(Date.now() / 1000), TF_IMAGE_BLOCKS);
    const start = Date.now();
    const { dataChannel } = await rpc('startStorageFileUpload', { filename: TF_IMAGE, size: TF_IMAGE_BYTES });
    const status = await postUpload(dataChannel, TF_IMAGE_BYTES, undefined, image);
    if (status !== 200) throw new Error(`the upload of ${TF_IMAGE} ended with HTTP ${status}`);
    tf.sums = blockChecksums(image);
    tf.forget = true;
    return { tfImageUploadSeconds: Math.round((Date.now() - start) / 100) / 10 };
  })());
  switches.httpMountCdrom = mountSwitch('httpMountCdrom', 'rom',
    () => rpc('mountWithHTTP', { url: image.url, mode: 'CDROM' }, 60_000));
  switches.httpMountDisk = mountSwitch('httpMountDisk', 'disk',
    () => rpc('mountWithHTTP', { url: image.url, mode: 'Disk' }, 60_000));
  let secureUrl = null;
  switches.httpsMountDisk = mountSwitch('httpsMountDisk', 'disk',
    () => rpc('mountWithHTTP', { url: secureUrl, mode: 'Disk' }, 60_000),
    async () => {
      secureUrl = (await image.secure()).url;
      return {};
    });
  switches.tfMountCdrom = mountSwitch('tfMountCdrom', 'rom',
    () => rpc('mountWithStorage', { filename: TF_IMAGE, mode: 'CDROM' }, 60_000), tfImage, true);
  switches.tfMountDisk = mountSwitch('tfMountDisk', 'disk',
    () => rpc('mountWithStorage', { filename: TF_IMAGE, mode: 'Disk' }, 60_000), tfImage, true);

  switches.upload = {
    prepare: async () => {
      const { bytesFree } = await rpc('getStorageSpace');
      if (!(bytesFree >= UPLOAD_BYTES)) throw new Error(`the TF card has ${bytesFree} bytes free; the upload needs ${UPLOAD_BYTES}`);
      return {};
    },
    on: async () => {
      await removeUploads();
      const filename = `${UPLOAD_PREFIX}${Date.now()}.img`;
      const { dataChannel } = await rpc('startStorageFileUpload', { filename, size: UPLOAD_BYTES });
      const current = { request: null, error: null };
      upload = current;
      postUpload(dataChannel, UPLOAD_BYTES, request => { current.request = request; }).then(
        status => { current.error = `the upload ended with HTTP ${status}`; },
        error => { current.error = error.message; });
    },
    off: async () => {
      upload?.request?.destroy();
      upload = null;
      await removeUploads();
    },
    isOn: () => upload !== null && upload.error === null,
    works: on => (on ? (upload?.request?.socket?.bytesWritten ?? 0) > 1024 * 1024 : switches.video.works(true)),
    sample: () => (upload ? { bytesSent: upload.request?.socket?.bytesWritten ?? 0, error: upload.error } : null),
  };

  const setHostMode = size => hostExec(host.displayMode(size), 60_000);
  const hostModeSwitch = (name, wanted) => {
    let hostMode = null;      // { from, to }, from prepare()
    let hostModeSet = false;  // this run has set the other mode
    return {
      prepare: async () => {
        if (!host.displayMode) {
          throw new Error(`the tool sets no display mode on a ${host.system} host; run with --without=${name}`);
        }
        hostMode = { ...otherMode(parseSize(await setHostMode())), to: wanted };
        return { [name === 'hostModeChange' ? 'hostMode' : name]: hostMode };
      },
      on: async () => {
        hostModeSet = true;
        await setHostMode(hostMode.to);
      },
      off: async () => {
        if (!hostModeSet) return;
        await setHostMode(hostMode.from);
        hostModeSet = false;
      },
      isOn: async () => {
        if (!hostMode) return false;
        if (upload) return hostModeSet;
        const now = await rpc('getVideoState').catch(() => null);
        if (!now?.ready) return null;
        const has = size => now.width === size.width && now.height === size.height;
        if (has(hostMode.from)) return false;
        return has(hostMode.to) && !(Math.abs(now.fps - hostMode.to.hz) > 1) ? true : null;
      },
      works: () => (upload ? true : switches.video.works(true)),
      sample: () => (hostModeSet ? { ...hostMode.to } : null),
    };
  };
  switches.hostModeChange = hostModeSwitch('hostModeChange', OTHER_SIZE);
  switches.hostMode60 = hostModeSwitch('hostMode60', MODE_60);

  switches.updateCheck = updateCheckSwitch(() => rpc('getUpdateStatus', {}, 10_000),
    () => (mounted ? UPDATE_CHECK_PAUSE_MS : UPDATE_CHECK_SERIES_PAUSE_MS));

  switches.qualityChange = {
    on: () => rpc('setStreamQualityFactor', { factor: QUALITY_MEDIUM }),
    off: () => rpc('setStreamQualityFactor', { factor: QUALITY_STANDING }),
    isOn: async () => (await rpc('getStreamQualityFactor')) === QUALITY_MEDIUM,
    works: () => switches.video.works(true),
  };

  switches.noisePicture = {
    on: async () => { image.served.pageNoise = true; },
    off: async () => { image.served.pageNoise = false; },
    isOn: () => noisePictureOn(pageNow()),
    works: () => switches.video.works(true),
    sample: () => {
      const { width, height, screenWidth, screenHeight } = pageNow() ?? {};
      return width === undefined ? null : { width, height, screenWidth, screenHeight };
    },
  };

  let usbCycle = null;
  switches.usbEmulation = {
    on: async () => {
      const cycle = usbCycle = { back: false, session: await switches.osServices.isOn().catch(() => false), mount: mounted, keys: keyTimer !== null };
      if (cycle.mount) await stopReading();
      await sound.offUsb(async () => {
        await rpc('setUsbEmulationState', { enabled: false });
        await sleep(USB_OFF_MS);
        await rpc('setUsbEmulationState', { enabled: true });
      });
      if (cycle.mount) {
        await until(async () => (await switches[cycle.mount].isOn()) === true, 30_000,
          `${remoteHost} does not have the Mini's medium again 30 s after USB emulation came back on`);
        await hostExec(host.startReader);
      }
      cycle.back = true;
    },
    off: async () => {
      usbCycle = null;
      if ((await rpc('getUsbEmulationState')) !== true) await rpc('setUsbEmulationState', { enabled: true });
    },
    isOn: () => usbCycle !== null && usbCycle.back,
    works: async on => {
      if (!on) return true;
      const video = await switches.video.works(true);
      if (video !== true) return video;
      if (usbCycle.session && !(await switches.osServices.isOn().catch(() => false))) return 'the sender has no session after USB emulation came back';
      if (usbCycle.mount && Date.now() - readAt >= 3000) return 'the host has not read the mounted image in the last 3 s';
      if (usbCycle.keys && Date.now() - keyReceivedAt >= 500) return 'the host has seen no key in the last half second';
      return true;
    },
  };

  let senderRestarted = false;
  switches.senderRestart = {
    on: async () => {
      senderRestarted = false;
      await hostExec(host.stopSender, 60_000);
      await hostExec(host.startSender, 60_000);
      senderRestarted = true;
    },
    off: async () => { senderRestarted = false; },
    isOn: async () => senderRestarted && await switches.osServices.isOn().catch(() => false),
    works: async on => {
      if (!on) return true;
      const wanted = (await rpc('getOsServicesSettings').catch(() => null))?.video_enabled;
      if (wanted && (await videoSource()) !== 'guest') return 'the picture does not come from the sender yet';
      return switches.video.works(true);
    },
  };

  switches.packetLoss = loss;

  const useHereButton = () => page.getByRole('button', { name: 'Use Here' });
  const watchSockets = async tab => {
    const signaling = signalingSockets();
    const session = await page.context().newCDPSession(tab);
    for (const name of SOCKET_EVENTS) session.on(name, params => signaling.event(name, params, Date.now()));
    await session.send('Network.enable');
    return { sockets: signaling.sockets, end: () => session.detach().catch(() => undefined) };
  };
  let firstTabSockets = null;
  switches.takeover = takeoverSwitch({
    openTab: async () => {
      const tab = await page.context().newPage();
      const signaling = await watchSockets(tab);
      return {
        load: () => tab.goto(miniUrl(), { waitUntil: 'commit', timeout: 30_000 }),
        sockets: signaling.sockets,
        peers: () => tab.evaluate(peerConnections).catch(() => null),
        firstFrame: timeoutMs => tab.evaluate(firstFrame, timeoutMs),
        close: () => tab.close(),
      };
    },
    first: {
      watch: async () => {
        await firstTabSockets?.end();
        firstTabSockets = await watchSockets(page);
      },
      endWatch: async () => {
        await firstTabSockets?.end();
        firstTabSockets = null;
      },
      sockets: () => firstTabSockets?.sockets() ?? [],
      peers: () => page.evaluate(peerConnections).catch(() => null),
      useHereShown: timeoutMs => useHereButton().waitFor({ state: 'visible', timeout: timeoutMs }).then(() => Date.now(), () => null),
      useHere: async () => {
        await page.evaluate(() => {
          window.__combinedLoadClick = new Promise(resolve => {
            document.addEventListener('click', () => resolve(Date.now()), { capture: true, once: true });
          });
        });
        await useHereButton().click({ timeout: 5000 });
        return page.evaluate(() => window.__combinedLoadClick);
      },
      firstFrame: timeoutMs => page.evaluate(firstFrame, timeoutMs),
      has: async () => ({ video: await switches.video.isOn(), useHere: await useHereButton().isVisible().catch(() => false) }),
    },
    sessionBack: async () => {
      const video = await switches.video.works(true);
      const sound = listening ? await switches.audio.works(true) : true;
      return video !== true ? video : sound;
    },
  });

  const vnc = kind => vncSwitch({
    kind, rpc,
    pageUrl: () => page.url(),
    watchKeys: async listener => {
      await keysWatched();
      keyListeners.add(listener);
      return () => keyListeners.delete(listener);
    },
    useHere: async () => {
      const shown = await useHereButton().waitFor({ state: 'visible', timeout: USE_HERE_SHOWN_MS }).then(() => true, () => false);
      if (shown) await useHereButton().click({ timeout: 5000 });
    },
    picturePaused: async () => Boolean((await stats())?.videoPausedBy?.includes('upload')),
    videoWorks: async () => (await switches.video.isOn() ? switches.video.works(true) : 'the page has no video after the viewer'),
  });
  switches.vncH264 = vnc('h264');
  switches.vncJpeg = vnc('jpeg');
  switches.vncZrle = vnc('zrle');

  const diagnostics = () => readDiagnostics(url);

  let update = null;
  let uptimeMs = null;
  switches.ota = {
    ends: ['osTerminal', 'osTerminalLight', 'osFiles', 'osFilesSmall', ...MOUNTS],
    prepare: async () => {
      if (!firmware) throw new Error('the list has ota; pass --image=<the firmware image that the Mini runs>');
      const running = (await diagnostics()).firmware;
      if (running.elfSha256 !== firmware.elfSha256) {
        throw new Error(`the Mini runs ${running.version}; ${firmwareFile} is ${firmware.version}` +
          (running.version === firmware.version ? ', another build of it' : ''));
      }
      return { firmware: running.version };
    },
    on: async () => {
      const current = { restarted: false, reloaded: false, checked: false, startedAt: Date.now(), refused: null };
      update = current;
      uptimeMs = null;
      tf.forget = true;
      await rpc('setUpdateApiUrl', { url: (await image.secure()).base });
      await sound.quiet();
      rpc('tryUpdate', {}, 30_000).catch(error => { current.refused = error.message; });
    },
    off: async () => {
      await rpc('setUpdateApiUrl', { url: UPDATE_SERVER });
      update = null;
      sound.resume();
    },
    isOn: async () => {
      if (!update) return false;
      const now = (await stats())?.nowMs ?? null;
      if (now !== null && uptimeMs !== null && now < uptimeMs) update.restarted = true;
      if (now !== null) uptimeMs = now;
      if (!update.restarted && update.refused && Date.now() - update.startedAt > 60_000) {
        throw new Error(`the Mini did not start the update: ${update.refused}`);
      }
      return update.restarted;
    },
    works: async on => {
      if (!on) return true;
      if (!update.reloaded) {
        update.reloaded = await page.goto(miniUrl(), { waitUntil: 'domcontentloaded' }).then(() => true, () => false);
        return false;
      }
      if (!(await switches.video.isOn())) return 'the page has no video after the restart';
      const video = await switches.video.works(true);
      if (video !== true) return video;
      if (!update.checked) {
        const now = await diagnostics();
        if (now.resetReason !== ESP_RST_SW) throw new Error(`the Mini restarted with reset reason ${now.resetReason}, not ${ESP_RST_SW} (a restart by the firmware)`);
        if (now.firmware.elfSha256 !== firmware.elfSha256) throw new Error(`the Mini runs ${now.firmware.version} after the update, and not the image, ${firmware.version}`);
        update.checked = true;
      }
      sound.resume();
      return true;
    },
    sample: () => ({ bytesServed: image.served.firmwareBytes, downloading: image.served.firmwareDownloads > 0 }),
  };

  const pageClock = beepClock();
  image.served.onPageReport = pageClock.report;
  const hearNow = take => page.evaluate(hearScript(take)).catch(() => null);
  let beepsHeard = 0;
  let listening = false;
  let heardHistory = [];
  switches.audio = {
    prepare: async () => {
      if ((await rpc('getUsbDevices')).audio === false) {
        throw new Error('the list has audio; the Mini\'s USB devices have no audio device (its setting "USB device")');
      }
      if (host.fullVolume) await hostExec(host.fullVolume);
      return {};
    },
    on: async () => {
      await rpc('setAudioConfig', { params: { enabled: true } });
      beepsHeard = 0;
      heardHistory = [];
      sound.turn(true);
      listening = true;
    },
    off: async () => {
      sound.turn(false);
      listening = false;
      const end = Date.now() + 15_000;
      for (;;) {
        try {
          await rpc('setAudioConfig', { params: { enabled: false } });
          return;
        } catch (e) {
          if (!/in progress/.test(e.message) || Date.now() > end) throw e;
          await sleep(500);
        }
      }
    },
    isOn: async () => (await rpc('getAudioConfig')).enabled === true,
    works: async on => {
      const shown = pageNow();
      if (!on) return shown?.sound === false || 'the target page has not reported its sound off';
      if (!shown?.audioOutput) return `the browser of the target page on ${remoteHost} has no audio output of the Mini`;
      if (!shown.sound) return 'the target page does not play its sound on the Mini\'s audio output';
      const heard = await hearNow(false);
      const now = Date.now();
      heardHistory = heardHistory.filter(entry => now - entry.t < 1300);
      const before = heardHistory.find(entry => now - entry.t >= 1000);
      heardHistory.push({ t: now, heard });
      const level = levelBetween(heard, before?.heard);
      if (level === undefined) return 'the browser has no report of the Mini\'s sound for the last second';
      return level >= AUDIO_HEARD_LEVEL ||
        `the browser decoded sound at a level of ${level.toFixed(4)} in the last second, and ${AUDIO_HEARD_LEVEL} makes it work`;
    },
    sample: async () => {
      const heard = await hearNow(true);
      if (!heard) return null;
      const { beeps, ...received } = heard;
      beepsHeard += beeps.length;
      return { ...received, pageSound: pageNow()?.sound ?? null, beeps: beepsHeard,
        beepsAt: beeps.map(at => Math.round(at * 10) / 10), beepClock: pageClock.now() };
    },
  };

  const hostMediaButton = async (click, shown) => {
    const popover = page.getByTestId('host-media-popover');
    const toggle = page.getByTestId('action-bar-host-media');
    if (!(await popover.isVisible())) await toggle.click();
    await page.getByTestId(click).click();
    await page.getByTestId(shown).waitFor();
    await toggle.click();
    await popover.waitFor({ state: 'hidden' });
  };
  const hostMedia = ({ part, wish, shared, state, works, sent = null }) => ({
    prepare: async () => {
      if ((await rpc('getUsbDevices'))[part] !== true) {
        throw new Error(`the list has ${part}; the Mini's USB devices have no ${part} (its setting "USB devices")`);
      }
      return {};
    },
    on: async () => {
      image.served[wish] = true;
      if (!(await page.evaluate(shared))) await hostMediaButton(`host-media-${part}-share`, `host-media-${part}-stop`);
    },
    off: async () => {
      if (await page.evaluate(shared)) await hostMediaButton(`host-media-${part}-stop`, `host-media-${part}-share`);
      image.served[wish] = false;
    },
    isOn: () => page.evaluate(shared).catch(() => false),
    works: async on => {
      const shown = pageNow();
      if (!shown) return `the target page on ${remoteHost} has not reported for 3 s`;
      if (!on) return shown[part] === null || `the target page on ${remoteHost} still has the Mini's ${part} open`;
      if (!shown[`${part}Input`]) return `the browser of the target page on ${remoteHost} has no ${part} of the Mini`;
      if (!shown[part]) return `the target page has not opened the Mini's ${part}` + (shown.mediaError ? ` (${shown.mediaError})` : '');
      return works(shown[part]);
    },
    sample: async () => {
      const shown = pageNow();
      return { ...await rpc(state).catch(() => null), hostReports: Boolean(shown), host: shown?.[part] ?? null,
        ...(sent ? { sent: await page.evaluate(sent).catch(() => null) } : {}) };
    },
  });
  switches.camera = hostMedia({
    part: 'camera', wish: 'pageCamera', state: 'getCameraState',
    shared: () => Boolean(window.__kvmTestHooks?.getCameraSendStats?.()),
    sent: () => window.__kvmTestHooks?.getCameraSendStats?.() ?? null,
    works: ({ framesPerSecond }) => framesPerSecond >= CAMERA_WORKS_FPS ||
      `the target page got ${framesPerSecond} frames from the Mini's camera in the last second, and ${CAMERA_WORKS_FPS} make it work`,
  });
  switches.microphone = hostMedia({
    part: 'microphone', wish: 'pageMicrophone', state: 'getMicrophoneState',
    shared: () => Boolean(window.__kvmTestHooks?._getPeerConnection?.()?.getSenders().some(sender => sender.track?.kind === 'audio')),
    works: ({ level }) => level >= MICROPHONE_WORKS_LEVEL ||
      `the target page heard the Mini's microphone at a level of ${level.toFixed(4)} in the last second, and ${MICROPHONE_WORKS_LEVEL} makes it work`,
  });

  let fakeCloud = null;
  let adoption = null;
  let afterAdoption = null;
  let returnUrl = url;
  switches.cloud = {
    prepare: async () => {
      if (!cloudKeysUrl) throw new Error('the list has cloud; the bench file must set JETKVM_MOCK_CLOUD_JWKS_URL');
      const { version } = (await diagnostics()).firmware;
      if (!version.includes('mockcloud')) throw new Error(`the Mini runs ${version}, which is not a build for the fake cloud (-DJETKVM_MOCK_CLOUD_JWKS_URL)`);
      fakeCloud ??= startFakeCloud(cloudKeysUrl, { tls: !plainCloud });
      return { cloud: fakeCloud.url };
    },
    on: async () => {
      await rpc('setCloudUrl', { apiUrl: fakeCloud.url, appUrl: fakeCloud.url });
      const deviceId = await rpc('getDeviceID');
      const state = await rpc('startCloudAdoption');
      adoption = null;
      afterAdoption = null;
      returnUrl = new URL(new URL(url).pathname, page.url()).href;
      try {
        adoption = { ...await adopt(page, fakeCloud.signInPage(deviceId, miniUrl(), state), fakeCloud.isNamePage), socketAt: null };
      } catch (e) {
        throw new Error(e.message + (fakeCloud.problem() ? ` (${fakeCloud.problem()}; run.sh installs a build for this cloud)` : ''));
      }
      afterAdoption = 'name page';
    },
    off: async () => {
      afterAdoption = null;
      await rpc('deregisterDevice').catch(() => undefined);
      await rpc('setCloudUrl', CLOUD);
    },
    isOn: async () => {
      if (afterAdoption === 'name page' && await page.goto(returnUrl, { waitUntil: 'domcontentloaded' }).then(() => true, () => false)) {
        afterAdoption = 'device page';
      }
      if (afterAdoption === 'device page' && await switches.video.isOn()) afterAdoption = null;
      if (afterAdoption) return null;
      return (await rpc('getCloudState')).connected;
    },
    works: async on => {
      if (!on) return true;
      if (!fakeCloud.connected()) return 'the cloud does not have the Mini\'s WebSocket';
      if (!(await switches.video.isOn())) return 'the page has no video after the adoption';
      return switches.video.works(true);
    },
    sample: () => {
      if (adoption && adoption.socketAt === null && fakeCloud.socketAt() >= adoption.adoptAt) adoption.socketAt = fakeCloud.socketAt();
      return { connected: fakeCloud?.connected() ?? false, ...fakeCloud?.handshakes(), ...adoption };
    },
  };

  switches.mqtt = mqttSwitch({ rpc, stats, address: new URL(image.base).hostname });

  const withRpc = httpsCalls({
    page, rpc,
    hasSession: () => switches.video.isOn(),
    ownRpc: async use => {
      const context = await page.context().browser().newContext({ ignoreHTTPSErrors: true });
      try {
        const own = await context.newPage();
        await own.goto(url, { waitUntil: 'domcontentloaded' });
        return await use(pageRpc(own));
      } finally {
        await context.close();
      }
    },
  });

  switches.tailscale = tailscaleSwitch({ page, url: miniUrl, rpc, withRpc, keyFile: tailscaleKeyFile });

  switches.wireguard = wireguardSwitch({ page, url: miniUrl, rpc });

  switches.https = httpsSwitch({
    withRpc,
    portOpen: () => new Promise(resolve => {
      const socket = net.connect({ host: new URL(httpsUrl).hostname, port: 443 });
      socket.setTimeout(2000, () => { socket.destroy(); resolve(false); });
      socket.once('connect', () => { socket.destroy(); resolve(true); });
      socket.once('error', () => resolve(false));
    }),
    trust: () => trustCertificateOf(httpsUrl),
    setSecure: on => { secure = on; },
    reload: async () => {
      if (page.url().startsWith('http')) await page.goto(miniUrl(), { waitUntil: 'domcontentloaded' });
    },
    works: async () => {
      if (!page.url().startsWith('http')) return true;
      if (!(await switches.video.isOn())) return 'the page has no video after moving to the other port';
      return switches.video.works(true);
    },
  });

  if (new URL(url).protocol === 'https:') {
    switches.https = {
      available: async () => false,
      on: async () => { throw new Error('https is not available on a bench whose address is the Mini\'s HTTPS port'); },
      off: async () => {},
      isOn: async () => false,
    };
  }

  const ordered = Object.fromEntries(VARIABLES.map(name => [name, switches[name]]));
  const close = async () => {
    watch.kill();
    keyWatch?.kill();
    await hostExec(host.closePage).catch(error => console.error(`cleanup: ${error.message}`));
    image.close();
    fakeCloud?.close();
  };
  const usbDrive = () => cdromDrive({
    enumerations: async () => (await fetch(new URL('/webrtc/stats?details=1', url), { signal: AbortSignal.timeout(10_000) })
      .then(response => response.json())).usbHid?.mountCount,
    mount: async () => {
      await switches.httpMountCdrom.prepare();
      await switches.httpMountCdrom.on();
      await until(switches.httpMountCdrom.isOn, 60_000, `${remoteHost} has no CD-ROM of the Mini 60 s after the mount before the list`);
    },
    unmount: async () => {
      await switches.httpMountCdrom.off();
      await until(async () => (await switches.httpMountCdrom.isOn()) === false, 60_000,
        `${remoteHost} keeps the Mini's CD-ROM 60 s after the unmount before the list`);
    },
  });
  const storedSettings = async ({ drive }) => ({ ...await setDefaults(rpc), ...(drive ? { usbDrive: await usbDrive() } : {}) });
  return { switches: ordered, host: host.system, hostExec, hostReports, showPage, storedSettings, close };
}
