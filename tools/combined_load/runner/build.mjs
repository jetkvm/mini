#!/usr/bin/env node
// Usage: node tools/combined_load/runner/build.mjs <bench> <dir> [--version=<ver>] [--plain-cloud] [--usb-debugging-off] [--memory-owners-off]
import { execFileSync, spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const CACHE_LIMIT = '150GB';
const MAX_DIFF_BYTES = 64 * 1024 * 1024;
const VERSION_HASH_SPACE = 36n ** 5n;

export const FIRMWARE_INPUTS = [
  'Dockerfile',
  '.dockerignore',
  'CMakeLists.txt',
  'dependencies.lock',
  'partitions.csv',
  ':(glob)sdkconfig*.defaults',
  'cmake',
  'components',
  'main',
  'patches',
  'third_party',
  'tools/keyboard_layouts',
  'tools/web_app',
  'frontend/internal',
  'frontend/jetkvm-ui',
];

export function benchFile(root, bench) {
  return fs.existsSync(bench) ? bench : path.join(root, 'tools', 'benches', `${bench}.env`);
}

export function readBench(file) {
  return Object.fromEntries(fs.readFileSync(file, 'utf8').split('\n')
    .map(line => line.match(/^([A-Z0-9_]+)=(.*)$/)).filter(Boolean)
    .map(m => [m[1], m[2].replace(/^(["'])(.*)\1$/, '$2')]));
}

export function benchBuildArguments(bench, plainCloud, usbDebugging = true, memoryOwners = true) {
  const board = { 'jetkvm-mini-ethernet': 'ethernet', 'jetkvm-mini-wireless': 'wifi' }[bench.JETKVM_SKU];
  if (!board) throw new Error(`JETKVM_SKU "${bench.JETKVM_SKU}" is not jetkvm-mini-ethernet or jetkvm-mini-wireless`);
  const keys = bench.JETKVM_MOCK_CLOUD_JWKS_URL ?? '';
  return {
    BOARD: board,
    WIFI_SETUP_LOG_CODE: bench.JETKVM_WIFI_SSID ? '1' : '0',
    MOCK_CLOUD_JWKS_URL: plainCloud ? keys : keys.replace(/^http:/, 'https:'),
    USB_DEBUGGING: usbDebugging ? '1' : '0',
    MEMORY_OWNERS: memoryOwners ? '1' : '0',
    VIDEO_TUNING: '1',
  };
}

export function outputInCheckout(root, directory) {
  const relative = path.relative(root, path.resolve(directory));
  if (!relative || relative.startsWith('..') || path.isAbsolute(relative)) return undefined;
  return relative.split(path.sep).join('/');
}

export function benchVersion(root, directory) {
  const git = (...args) => execFileSync('git', ['-C', root, ...args], { encoding: 'utf8', maxBuffer: MAX_DIFF_BYTES }).trim();
  const gitRaw = (...args) => execFileSync('git', ['-C', root, ...args], { maxBuffer: MAX_DIFF_BYTES });
  const latest = git('tag', '-l', 'release/*').split('\n').map(tag => tag.replace(/^release\//, ''))
    .filter(tag => /^\d+\.\d+\.\d+$/.test(tag))
    .sort((a, b) => a.localeCompare(b, undefined, { numeric: true })).pop();
  if (!latest) throw new Error('no release/X.Y.Z tag to count from');
  const output = outputInCheckout(root, directory);
  const pathspecs = [...FIRMWARE_INPUTS, ...(output ? [`:(exclude,literal)${output}`] : [])];
  const commit = git('log', '-n', '1', '--format=%H', '--', ...FIRMWARE_INPUTS) || git('rev-parse', 'HEAD');
  const status = gitRaw('status', '--porcelain=v1', '-z', '--', ...pathspecs);
  if (status.length === 0) return `${latest}-g${commit.slice(0, 5)}`;

  const hash = createHash('sha256');
  hash.update(commit).update('\0');
  hash.update(gitRaw('diff', '--binary', 'HEAD', '--', ...pathspecs)).update('\0');
  const untracked = gitRaw('ls-files', '--others', '--exclude-standard', '-z', '--', ...pathspecs)
    .toString('utf8').split('\0').filter(Boolean).sort();
  for (const rel of untracked) {
    const full = path.join(root, rel);
    const stat = fs.lstatSync(full);
    hash.update(rel).update('\0');
    if (stat.isSymbolicLink()) {
      hash.update('L\0').update(fs.readlinkSync(full)).update('\0');
    } else if (stat.isFile()) {
      hash.update('F\0').update(String(stat.mode & 0o777)).update('\0')
        .update(createHash('sha256').update(fs.readFileSync(full)).digest()).update('\0');
    } else {
      hash.update('O\0').update(String(stat.mode)).update('\0');
    }
  }
  const tag = (BigInt(`0x${hash.digest('hex').slice(0, 12)}`) % VERSION_HASH_SPACE).toString(36).padStart(5, '0');
  return `${latest}-e${tag}`;
}

const run = (args, stdio = ['ignore', 2, 2]) => spawnSync('docker', args, { stdio }).status === 0;

export function benchBuilder(bench) {
  const host = bench.JETKVM_BUILD_HOST;
  if (!host) return undefined;
  const builder = `jetkvm-${host.replace(/[^A-Za-z0-9]+/g, '-')}`;
  let driver = ['--driver', 'docker-container', `ssh://${host}`];
  if (host.startsWith('tcp://')) {
    const certs = path.join(os.homedir(), '.docker', 'buildx', 'certs', builder);
    const files = { cacert: 'ca.pem', cert: 'client.pem', key: 'client-key.pem' };
    if (Object.values(files).some(file => !fs.existsSync(path.join(certs, file)))) {
      throw new Error(`the client files of ${host} are not all in ${certs}: ${Object.values(files).join(', ')}`);
    }
    driver = ['--driver', 'remote', '--driver-opt',
      Object.entries(files).map(([name, file]) => `${name}=${path.join(certs, file)}`).join(','), host];
  }
  const exists = () => run(['buildx', 'inspect', builder], 'ignore');
  if (!exists() && !run(['buildx', 'create', '--name', builder, ...driver]) && !exists()) {
    throw new Error('docker buildx create failed');
  }
  return builder;
}

export function buildImage(root, bench, { directory, plainCloud = false, usbDebugging = true, memoryOwners = true, version }) {
  const docker = args => {
    if (!run(args)) throw new Error(`docker ${args.slice(0, 2).join(' ')} failed`);
  };
  const host = bench.JETKVM_BUILD_HOST;
  const builder = benchBuilder(bench);
  const values = { VERSION: version ?? benchVersion(root, directory), ...benchBuildArguments(bench, plainCloud, usbDebugging, memoryOwners) };
  console.error(`building ${values.VERSION} (${values.BOARD}) on ${host ?? 'this machine'}`);
  const output = outputInCheckout(root, directory);
  const copy = output && fs.mkdtempSync(path.join(os.tmpdir(), 'jetkvm-build-'));
  try {
    if (copy) {
      fs.copyFileSync(path.join(root, 'Dockerfile'), path.join(copy, 'Dockerfile'));
      fs.writeFileSync(path.join(copy, 'Dockerfile.dockerignore'),
        `${fs.readFileSync(path.join(root, '.dockerignore'), 'utf8')}\n/${output}\n`);
    }
    docker(['buildx', 'build', ...(builder ? ['--builder', builder] : []),
      ...(copy ? ['--file', path.join(copy, 'Dockerfile')] : []),
      ...Object.entries(values).flatMap(([name, value]) => ['--build-arg', `${name}=${value}`]),
      '--output', `type=local,dest=${directory}`, root]);
  } finally {
    if (copy) fs.rmSync(copy, { recursive: true, force: true });
  }
  if (builder && !run(['buildx', 'prune', '--builder', builder, '--max-used-space', CACHE_LIMIT, '--force'], 'ignore')) {
    console.error(`the cache of the builder ${builder} is not cut down to 150 GiB: docker buildx prune failed`);
  }
  return path.join(directory, 'jetkvm-mini.bin');
}

if (process.argv[1] && fs.realpathSync(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [bench, directory, ...options] = process.argv.slice(2);
  const args = Object.fromEntries(options.map(option => {
    const [name, ...value] = option.replace(/^--/, '').split('=');
    return [name, value.join('=') || true];
  }));
  if (!bench || !directory || directory.startsWith('--') || Object.keys(args).some(name => !['version', 'plain-cloud', 'usb-debugging-off', 'memory-owners-off'].includes(name)) || args.version === true) {
    console.error('usage: build.mjs <bench> <directory> [--version=<version>] [--plain-cloud] [--usb-debugging-off] [--memory-owners-off]');
    process.exit(2);
  }
  const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..', '..');
  try {
    console.log(buildImage(root, readBench(benchFile(root, bench)),
      { directory: path.resolve(directory), plainCloud: Boolean(args['plain-cloud']),
        usbDebugging: !args['usb-debugging-off'], memoryOwners: !args['memory-owners-off'], version: args.version }));
  } catch (e) {
    console.error(`no image: ${e.message}`);
    process.exit(1);
  }
}
