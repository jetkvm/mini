#!/usr/bin/env node
// Usage: node tools/combined_load/runner/run.mjs <bench> --image=<file> [--install]
//        [--release-layout-image=<file>] [--list=short|full|vpnUpload] [--without=<var>,...] [--out=<dir>] [--plain-cloud]
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { MICROPHONE_TONE_AMPLITUDE, MICROPHONE_TONE_HZ, toneWav } from './audio.mjs';
import { benchFile as findBenchFile, readBench } from './build.mjs';
import { allOff as turnAllOff, drive, notTestedIn, overHttp, until, validateList, withoutVariables } from './driver.mjs';
import { BOARDS, EXIT, changeLine, expand, finishSeconds, judge, notTestedLine, readJsonc, readRows, report, secondsNotNormal, toolVersion, validateCriteria, validateKnown } from './judge.mjs';
import { hardwareVideoDecoders, launchBrowser } from './page.mjs';
import { startRecorder, taskStacksRow, toolLink } from './recorder.mjs';
import { MOUNTS, VARIABLES, createSwitches, senderOverride } from './switches.mjs';
import { SENDER_PROTOCOL_ERROR, senderLogCommands } from '../../integration/lib/sender_host.mjs';
import { serverRefusal } from './wireguard.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..', '..', '..');
const [benchArg, ...options] = process.argv.slice(2);
const args = Object.fromEntries(options.map(a => {
  const [k, ...v] = a.replace(/^--/, '').split('=');
  return [k, v.join('=') || true];
}));
if (!benchArg || benchArg.startsWith('--')) {
  console.error('usage: run.mjs <bench> --image=<file> [--install] [--release-layout-image=<file>] [--list=<name>] [--without=<variable>,...] [--out=<dir>] [--plain-cloud]');
  process.exit(2);
}

const benchFile = findBenchFile(root, benchArg);
const bench = readBench(benchFile);
const url = bench.JETKVM_URL;
const remoteHost = bench.JETKVM_COMBINED_LOAD_HOST || bench.JETKVM_REMOTE_HOST;
if (!url || !remoteHost) {
  console.error(`${benchFile} must set JETKVM_URL and JETKVM_REMOTE_HOST or JETKVM_COMBINED_LOAD_HOST`);
  process.exit(2);
}
if (new URL(url).protocol === 'https:') {
  console.error(`${benchFile}: use the Mini's HTTP address in JETKVM_URL; the lists enable HTTPS themselves`);
  process.exit(2);
}

const board = BOARDS[bench.JETKVM_SKU];
if (!board) {
  console.error(`${benchFile}: JETKVM_SKU must be one of ${Object.keys(BOARDS).join(', ')}`);
  process.exit(2);
}
const lists = readJsonc(path.join(here, '..', 'lists.jsonc'));
const criteria = readJsonc(path.join(here, '..', board, 'criteria.jsonc'));
const known = readJsonc(path.join(here, '..', board, 'known-failures.jsonc'));
for (const list of Object.values(lists)) validateList(list, VARIABLES);
const without = args.without ? String(args.without).split(',') : [];
const unknown = without.find(name => !VARIABLES.includes(name));
if (unknown !== undefined) {
  console.error(`--without: unknown variable "${unknown}"; the variables are ${VARIABLES.join(', ')}`);
  process.exit(2);
}
const tailscaleKeyFile = process.env.JETKVM_TAILSCALE_AUTH_KEY_FILE;
const leftOut = without.map(variable => ({ variable, reason: '--without' }));
const noWireguard = without.includes('wireguard') ? null : serverRefusal();
if (noWireguard) {
  console.error(`${noWireguard}: the states with wireguard are left out`);
  without.push('wireguard');
  leftOut.push({ variable: 'wireguard', reason: noWireguard });
}
const VPN_UPLOAD = 'vpnUpload';
const releaseLayoutImage = args['release-layout-image'];
const names = [args.list || 'short'];
if (releaseLayoutImage && names[0] !== VPN_UPLOAD) names.unshift(VPN_UPLOAD);
const imageFor = name => (name === VPN_UPLOAD && releaseLayoutImage) || args.image;
if (names.some(name => !lists[name])) {
  console.error(`lists.jsonc has no list "${args.list}"; it has ${Object.keys(lists).join(', ')}`);
  process.exit(2);
}
const withoutHttps = without.includes('https');
const dropVariables = without.filter(name => name !== 'https');
const planned = Object.fromEntries(names.map(name => [name, lists[name]]));
for (const name of names) {
  lists[name] = withoutVariables(lists[name], dropVariables);
  if (withoutHttps) lists[name] = overHttp(lists[name]);
}
const empty = names.find(name => lists[name].length === 0);
if (empty !== undefined) {
  console.error(`--without=${args.without} leaves no state in the list "${empty}"`);
  process.exit(2);
}
validateCriteria(criteria, VARIABLES);
validateKnown(known, VARIABLES, criteria);
const SETTLE_LOOKS_BACK_MS = 60_000 + 1000 *
  Math.max(0, ...expand(known).map(entry => (entry.tolerateSeconds ?? 0) + (entry.recoverySeconds ?? 0)));

const out = args.out || path.join(root, '.e2e-out', `combined-load-${new Date().toISOString().replace(/[:.]/g, '-')}`);
if (!args.image && (args.install || names.some(name => lists[name].some(step => step.state.ota)))) {
  console.error('a list has ota, or --install is given; pass --image=<the firmware image that the Mini runs>');
  process.exit(2);
}
if (releaseLayoutImage && !args.install) {
  console.error('--release-layout-image needs --install: the Mini runs one image, and the two lists need different ones');
  process.exit(2);
}
const missing = [args.image, releaseLayoutImage].find(file => file && !fs.existsSync(file));
if (missing) {
  console.error(`no firmware image: ${missing}`);
  process.exit(2);
}
const tool = toolVersion(root);
let sender;
try {
  sender = senderOverride(process.env);
} catch (e) {
  console.error(e.message);
  process.exit(2);
}

const microphoneTone = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'combined-load-')), 'microphone.wav');
fs.writeFileSync(microphoneTone, toneWav(MICROPHONE_TONE_HZ, 1, MICROPHONE_TONE_AMPLITUDE));
const browser = await launchBrowser(root, { media: { origin: new URL(url).origin, audioFile: microphoneTone } });
const hardware = await hardwareVideoDecoders(browser);
if (hardware.length) {
  console.error(`the tool's browser decodes video in hardware (${hardware.map(decoder => decoder.profile).join(', ')}); ` +
    'combined load needs a browser that decodes in software, which --disable-accelerated-video-decode gives on a machine whose Chrome honours it');
  await browser.close();
  process.exit(2);
}
const context = await browser.newContext({ viewport: { width: 1920, height: 1080 }, ignoreHTTPSErrors: true });
const page = await context.newPage();
let created;
try {
  created = await createSwitches({
    page, url, remoteHost, firmwareFile: args.image, cloudKeysUrl: bench.JETKVM_MOCK_CLOUD_JWKS_URL,
    plainCloud: Boolean(args['plain-cloud']), sender, tailscaleKeyFile,
  });
} catch (e) {
  console.error(e.message);
  await browser.close();
  process.exit(2);
}
const { switches, host, hostExec, hostReports, showPage, storedSettings, close } = created;

const notTested = {};
let leftOn = [];
async function allOff(strict) {
  leftOn = await turnAllOff(switches, VARIABLES, { strict, noVideo: `no video from ${url} after 60 s` });
}

let interrupted = false;
process.on('SIGINT', () => { interrupted = true; });
process.on('SIGTERM', () => { interrupted = true; });

async function run(name) {
  let list = lists[name];
  const directory = path.join(out, name);
  fs.mkdirSync(directory, { recursive: true });
  const recording = path.join(directory, 'recording.jsonl');
  const left = [...leftOut];
  let completed = false;
  let recorder = null;
  let started = false;
  const beforeUpdates = [];
  console.log(`\nlist ${name}  target ${url}  output ${directory}`);
  try {
    if (list.some(step => step.state.https) && switches.https.available && !(await switches.https.available())) {
      console.log(`HTTPS is not available on this firmware: running ${name} over HTTP`);
      list = overHttp(list);
      left.push({ variable: 'https', reason: 'the firmware does not have it' });
    }
    if (list.some(step => step.state.tailscale) && !(await switches.tailscale.available())) {
      list = withoutVariables(list, ['tailscale']);
      left.push({ variable: 'tailscale', reason: 'no key, and the Mini is not in a tailnet' });
    }
    notTested[name] = notTestedIn(planned[name], list, left);
    if (name === VPN_UPLOAD && !list.some(step => step.state.upload)) {
      const text = `LEFT OUT\n${notTestedLine(notTested[name])}`;
      fs.writeFileSync(path.join(directory, 'report.txt'), `${text}\n`);
      console.log(text);
      return 'left out';
    }
    for (const variable of VARIABLES.filter(variable => list.every(step => step.state[variable]))) {
      if (switches[variable].available && !(await switches[variable].available())) {
        console.log(`the list ${name} is left out: the Mini's firmware does not have ${variable}, which each of its states needs`);
        return 'left out';
      }
    }
    started = true;
    await until(hostReports, 30_000, `${remoteHost} does not report its CD-ROM drive after 30 s`);
    await switches.video.on();
    await until(switches.video.isOn, 60_000, `no video from ${url} after 60 s`);
    const settings = await storedSettings({ drive: list.some(step => MOUNTS.some(mount => step.state[mount])) });
    await until(switches.video.isOn, 60_000, `no video from ${url} 60 s after the Mini's settings were set to their defaults`);
    const shown = await showPage();
    const facts = {};
    for (const variable of VARIABLES.filter(variable => list.some(step => step.state[variable]))) {
      Object.assign(facts, await switches[variable].prepare?.());
    }
    await allOff(true);
    const state = {};
    const link = await toolLink(url);
    const senderLog = list.some(step => step.state.osServices) ? senderLogCommands(host) : null;
    const logSince = senderLog && Number((await hostExec(senderLog.now)).trim());
    const withoutFullStats = now => MOUNTS.some(mount => mount.startsWith('tf') && now[mount]);
    recorder = startRecorder(recording, { page, url, switches, state, link, withoutFullStats, beforeRestart: now => Boolean(now.ota) });
    recorder.record({ run: { list: name, board, url, remoteHost, host, cores: os.cpus().length, toolInterface: link?.name, tool, settings, notTested: notTested[name], ...shown, ...facts } });
    const driven = { ...switches, ota: { ...switches.ota, on: () => {
      beforeUpdates.push(taskStacksRow(url, 'before the update'));
      return switches.ota.on();
    } } };
    let judged = {};
    const secondsSoFar = pending => {
      if (judged.rows !== recorder.rows.length || judged.startedAt !== pending.startedAt) {
        const recent = recorder.rows.filter((row, index) => index === 0 || row.t >= pending.startedAt - SETTLE_LOOKS_BACK_MS);
        judged = { rows: recorder.rows.length, startedAt: pending.startedAt,
          seconds: secondsNotNormal([...recent, pending], criteria, known) };
      }
      return judged.seconds;
    };
    completed = await drive(list, driven, state, row => {
      console.log(changeLine(row));
      recorder.record(row);
    }, () => interrupted, (change, at) => finishSeconds(criteria, change, at), secondsSoFar);
    if (senderLog) {
      recorder.record({ senderLog: await hostExec(senderLog.log(logSince), 60_000).then(output => {
        const entries = senderLog.entries(output, logSince);
        return { since: logSince, lines: entries.length,
          protocolErrors: entries.filter(entry => SENDER_PROTOCOL_ERROR.test(entry.message)).map(entry => entry.message) };
      }, error => ({ since: logSince, error: error.message })) });
    }
  } catch (e) {
    console.error(`the run did not take place: ${e.message}`);
  } finally {
    await recorder?.stop(async () => [...await Promise.all(beforeUpdates), await taskStacksRow(url, 'end of the list')]);
    if (started) await allOff(false);
  }
  if (!recorder || interrupted) return 'not run';
  const rows = readRows(recording);
  const verdict = judge(rows, criteria, known);
  const text = report(verdict, rows[0].t) + (completed ? '' : '\nThe list ended at the failed change.');
  fs.writeFileSync(path.join(directory, 'report.txt'), text + '\n');
  console.log(text);
  return verdict.outcome;
}

async function install(image) {
  const installer = spawn(process.execPath, [path.join(root, 'tools', 'integration', 'lib', 'install.mjs')],
    { stdio: 'inherit', env: { ...process.env, INTEGRATION_BENCH: benchFile, INTEGRATION_IMAGE: image } });
  return await new Promise(resolve => installer.on('close', status => resolve(status === 0)));
}

const results = {};
try {
  for (const name of names) {
    if (!interrupted && (!args.install || await install(imageFor(name)))) results[name] = await run(name);
  }
} finally {
  await close();
  await browser.close();
}
if (names.length > 1) {
  console.log('');
  for (const name of names) {
    console.log(`${(results[name] ?? 'not run').toUpperCase().padEnd(12)} ${name}${notTested[name]?.length ? `  ${notTestedLine(notTested[name])}` : ''}`);
  }
}
if (leftOn.length > 0) console.error(`\nLEFT ON  ${leftOn.join(', ')}: the cleanup could not turn this off, and the Mini is not as it was before the run`);
const all = names.map(name => results[name] ?? 'not run');
const worst = status => all.some(result => EXIT[result] === status);
process.exit(all.includes('not run') ? 2 : worst(1) ? 1 : worst(3) ? 3 : 0);
