import assert from 'node:assert/strict';
import { test } from 'node:test';
import { apiAccess, jpegSize } from '../lib/api.mjs';
import { hostAgent } from '../lib/host.mjs';
import { keyboard, spaceReachesHost } from '../lib/keys.mjs';
import { connect, until } from '../lib/mini.mjs';

const NO_TOKEN = -32001;
const ROLE_TOO_LOW = -32002;
const API_OFF = -32004;
const PERSON_INPUT = -32005;
const NO_METHOD = -32601;
const BAD_PARAMETER = -32602;

const KEY_J = 36;
const KEY_E = 18;
const KEY_T = 20;
const SPACE = 0x2c;
const ESCAPE = 0x29;

const RELEASE_KEYS = { modifier: 0, keys: [0, 0, 0, 0, 0, 0] };

const refusal = reply => [reply.status, reply.json?.error?.code];

const decoded = (mini, bytes) => mini.page.evaluate(async base64 => {
  const binary = Uint8Array.from(atob(base64), character => character.charCodeAt(0));
  const bitmap = await createImageBitmap(new Blob([binary], { type: 'image/jpeg' }));
  return { width: bitmap.width, height: bitmap.height };
}, bytes.toString('base64'));

test('a token calls the methods of its role without a browser session, until a person revokes it', { timeout: 120_000 }, async t => {
  const mini = await connect();
  let api = null;
  t.after(async () => {
    try {
      await mini.open();
      await api?.restore();
    } finally {
      await mini.close();
    }
  });
  api = await apiAccess(mini);
  const view = await api.token('view');
  const control = await api.token('control');
  const deviceId = (await mini.status()).deviceId;
  const tokensBefore = (await mini.rpc('getApiAccess')).tokens.map(token => token.id).sort();
  await mini.leave();

  const read = await view.rpc('getDeviceID');
  assert.deepEqual([read.status, read.json], [200, { jsonrpc: '2.0', id: read.json.id, result: deviceId }]);
  const cloud = await view.rpc('getCloudState');
  assert.equal(cloud.status, 200);
  assert.equal(typeof cloud.json.result.connected, 'boolean');
  assert.equal(typeof cloud.json.result.online, 'boolean');
  assert.deepEqual(refusal(await api.anonymous('getCloudState')), [401, NO_TOKEN]);
  assert.deepEqual(refusal(await api.anonymous('getDeviceID')), [401, NO_TOKEN], 'a call without a token');
  assert.deepEqual(refusal(await api.call('/api/rpc', `${view.secret}x`, 'getDeviceID')), [401, NO_TOKEN], 'a call with a changed token');
  assert.deepEqual(refusal(await view.rpc('keyboardReport', RELEASE_KEYS)), [403, ROLE_TOO_LOW], 'input with the View role');
  assert.deepEqual(refusal(await control.rpc('getNetworkSettings')), [403, ROLE_TOO_LOW], 'a setting with the Control role');
  assert.deepEqual(refusal(await control.rpc('createApiToken', { name: 'more', role: 'admin', client: 'api' })), [403, ROLE_TOO_LOW],
    'a token makes no token');
  assert.deepEqual(refusal(await control.rpc('noSuchMethod')), [200, NO_METHOD]);

  const tools = async token => (await token.mcp('tools/list')).json.result.tools.map(tool => tool.name);
  assert.deepEqual(await tools(view), ['screenshot', 'zoom'], 'the tools of the View role');
  const controlTools = await tools(control);
  assert.ok(controlTools.includes('type_text') && !controlTools.includes('call_method'),
    `the Control role has type_text and not call_method: ${controlTools.join(', ')}`);
  const hidden = await control.tool('call_method', { method: 'getNetworkSettings' });
  assert.equal(hidden, undefined, 'a tool above the role of the token is not callable');

  await mini.open();
  assert.deepEqual((await mini.rpc('getApiAccess')).tokens.map(token => token.id).sort(), tokensBefore, 'the refused createApiToken made no token');
  await view.revoke();
  assert.deepEqual(refusal(await view.rpc('getDeviceID')), [401, NO_TOKEN], 'a revoked token');
  await mini.rpc('setApiAccessEnabled', { enabled: false });
  assert.deepEqual(refusal(await control.rpc('getDeviceID')), [403, API_OFF], 'a token while API access is off');
  await mini.rpc('setApiAccessEnabled', { enabled: true });
  assert.equal((await control.rpc('getDeviceID')).status, 200, 'the token works again when API access is on');
});

test('a certificate token has no access outside custom TLS certificate management', { timeout: 120_000 }, async t => {
  const mini = await connect();
  let api = null;
  t.after(async () => {
    try {
      await mini.open();
      await api?.restore();
    } finally {
      await mini.close();
    }
  });
  api = await apiAccess(mini);
  const cert = await api.token('certificate');
  const admin = await api.token('admin');
  const tokens = (await mini.rpc('getApiAccess')).tokens;
  assert.equal(tokens.find(token => token.id === cert.id)?.role, 'certificate', 'the web UI receives the complete certificate role');
  assert.equal(tokens.find(token => token.id === admin.id)?.role, 'admin', 'existing roles are unchanged');
  await mini.leave();

  for (const method of ['ping', 'getNetworkSettings', 'keyboardReport', 'factoryReset', 'createApiToken']) {
    assert.deepEqual(refusal(await cert.rpc(method)), [403, ROLE_TOO_LOW], method);
  }
  assert.deepEqual(refusal(await cert.screenshot()), [403, ROLE_TOO_LOW]);
  assert.deepEqual(refusal(await cert.mcp('tools/list')), [403, ROLE_TOO_LOW]);
  const before = await admin.rpc('getTLSState');
  if (before.json?.error?.code === NO_METHOD) return;
  assert.equal(before.status, 200);
  assert.deepEqual((await cert.rpc('getTLSState')).json.result, before.json.result);
  assert.equal(before.json.result.privateKey, '');
  const custom = { mode: 'custom', certificate: 'not a certificate', privateKey: 'not a key' };
  for (const params of [undefined, {}, { state: { mode: 'disabled' } }, { state: { mode: 'self-signed' } },
    { state: { ...custom, privateKey: '' } }, { state: { ...custom, forceHttps: false } },
    { state: custom, forceHttps: false }]) {
    assert.deepEqual(refusal(await cert.rpc('setTLSState', params)), [403, ROLE_TOO_LOW]);
  }
  // Valid request shape reaches the existing TLS parser, but invalid PEM cannot change TLS.
  const invalid = await cert.rpc('setTLSState', { state: custom });
  assert.equal(invalid.status, 200);
  assert.equal(invalid.json.error.code, -32603);
  assert.deepEqual((await cert.rpc('getTLSState')).json.result, before.json.result);
});

// OS Services video replaces the picture of the HDMI input, so the test
// turns it off.
test('a screenshot is a JPEG of the screen, also with no browser session, and a region gives a part of it', { timeout: 180_000 }, async t => {
  const mini = await connect();
  let api = null;
  t.after(async () => {
    try {
      await mini.open();
      await api?.restore();
    } finally {
      await mini.close();
    }
  });
  if ((await mini.rpc('getOsServicesSettings')).video_enabled) {
    await mini.rpc('setOsServicesSettings', { settings: { video_enabled: false } });
  }
  const source = await until(() => mini.rpc('getVideoState'), state => state.source === 'physical' && (state.ready || state.error), 45);
  if (!source.ready) {
    t.skip(`needs a picture on the HDMI input; the Mini reports ${source.error}`);
    return;
  }
  api = await apiAccess(mini);
  const view = await api.token('view');
  // The Mini stops capture when no browser is connected.
  await mini.leave();

  const whole = await view.screenshot();
  assert.deepEqual([whole.status, whole.type], [200, 'image/jpeg'], whole.json?.error?.message);
  const size = jpegSize(whole.bytes);
  assert.deepEqual(await decoded(mini, whole.bytes), size, 'the browser decodes the JPEG at the size of its header');
  assert.ok(size.width <= 1280 && size.height <= 720, `at most 1280x720: ${size.width}x${size.height}`);
  // The PPA scale can drop up to 14 source pixels at the right and bottom.
  const shape = (size.width / size.height) / (source.width / source.height);
  assert.ok(Math.abs(shape - 1) < 0.03, `${size.width}x${size.height} keeps the shape of the ${source.width}x${source.height} screen`);

  const region = { x: size.width / 4 & ~1, y: size.height / 4 & ~1, width: size.width / 2 & ~1, height: size.height / 2 & ~1 };
  const part = await view.screenshot(`?region=${region.x},${region.y},${region.width},${region.height}`);
  assert.deepEqual([part.status, part.type], [200, 'image/jpeg'], part.json?.error?.message);
  const partSize = await decoded(mini, part.bytes);
  assert.ok(partSize.width >= region.width - 2 && partSize.height >= region.height - 2 && partSize.width <= 1280 && partSize.height <= 720,
    `the part ${partSize.width}x${partSize.height} has at least the ${region.width}x${region.height} pixels of the region`);
  assert.ok(Math.abs(partSize.width / partSize.height - region.width / region.height) < 0.02,
    `the part ${partSize.width}x${partSize.height} keeps the shape of the region ${region.width}x${region.height}`);

  assert.deepEqual(refusal(await view.screenshot(`?region=0,0,${size.width + 2},10`)), [400, BAD_PARAMETER], 'a region wider than the picture');
  assert.deepEqual(refusal(await view.screenshot('?region=left')), [400, BAD_PARAMETER], 'a region that is no rectangle');

  const tool = await view.tool('screenshot');
  assert.equal(tool.isError, undefined, tool.content?.[0]?.text);
  assert.deepEqual(tool.content.map(item => item.type), ['text', 'image']);
  assert.deepEqual(await decoded(mini, Buffer.from(tool.content[1].data, 'base64')), size, 'the picture of the screenshot tool');

  let stop = false;
  const shots = (async () => {
    const statuses = [];
    while (!stop) statuses.push((await view.screenshot()).status);
    return statuses;
  })();
  try {
    await mini.open();
    await until(mini.frames, count => count > 0, 30);
  } finally {
    stop = true;
  }
  const statuses = await shots;
  assert.ok(statuses.length > 0 && statuses.every(status => status === 200 || status === 503),
    `screenshots during the start of a session answer 200 or 503: ${statuses.join(' ')}`);
});

test('text that a token types reaches the host, and a person has priority over the token', { timeout: 180_000 }, async t => {
  const host = await hostAgent(t);
  if (!host) return;
  const mini = await connect();
  let api = null;
  t.after(async () => {
    try {
      await mini.open();
      await mini.rpc('setPersonControl', { held: false }).catch(() => undefined);
      // In the overview of a GNOME host the typed text starts a search, and
      // the overview then stays over the windows of the next suite.
      const keys = await keyboard(mini);
      for (const press of [true, false, true, false]) await keys.press(ESCAPE, press);
      await api?.restore();
    } finally {
      await mini.close();
    }
  });
  api = await apiAccess(mini);
  const control = await api.token('control');
  await spaceReachesHost(mini, host, 30);
  const keys = await keyboard(mini);
  const typed = async () => (await host.get('/events/keyboard')).filter(event => event.type === 'key_press').map(event => event.code);
  const inputReply = async () => refusal(await control.rpc('keyboardReport', RELEASE_KEYS));
  const inputAllowed = () => until(inputReply, ([status, code]) => status === 200 && code === undefined, 10);

  // The person's space key above holds token input for 5 seconds.
  await inputAllowed();
  await host.clear('/events/keyboard');
  const result = await control.tool('type_text', { text: 'jet' });
  assert.equal(result.isError, undefined, result.content?.[0]?.text);
  assert.deepEqual(await until(typed, codes => codes.length >= 3, 5), [KEY_J, KEY_E, KEY_T], 'the host gets the keys j, e, t in this order');
  const activity = await until(() => mini.events('apiActivity'), events => events.some(event => event.token === control.name), 5);
  assert.ok(activity.some(event => event.token === control.name && event.client === 'api'), 'the web UI gets the name of the token that types');

  await keys.press(SPACE, true);
  await keys.press(SPACE, false);
  const pressedAt = Date.now();
  // The key travels on the data channel, the token's call on HTTP.
  await until(inputReply, ([status, code]) => status === 409 && code === PERSON_INPUT, 2);
  assert.equal((await control.rpc('getDeviceID')).status, 200, 'a method that sends no input is not held back');
  await inputAllowed();
  const heldMs = Date.now() - pressedAt;
  assert.ok(heldMs >= 4000 && heldMs <= 8000, `the token's input is held back for 5 seconds: ${heldMs} ms`);

  await mini.rpc('setPersonControl', { held: true });
  assert.equal((await mini.rpc('getApiAccess')).personControl, true);
  await host.clear('/events/keyboard');
  assert.deepEqual(refusal(await control.rpc('keyboardReport', RELEASE_KEYS)), [409, PERSON_INPUT], 'input while a person has control');
  const held = await control.tool('type_text', { text: 'jet' });
  assert.equal(held.isError, true, 'type_text while a person has control');
  await new Promise(resolve => setTimeout(resolve, 1000));
  assert.deepEqual(await typed(), [], 'the host gets no key of the token while a person has control');
  await mini.rpc('setPersonControl', { held: false });
  await inputAllowed();

  await host.clear('/events/keyboard');
  const text = 'j'.repeat(200);
  const typing = control.tool('type_text', { text });
  await until(typed, codes => codes.length >= 5, 10);
  await keys.press(SPACE, true);
  await keys.press(SPACE, false);
  const cut = await typing;
  assert.equal(cut.isError, true, `type_text that a person's key cut short reports an error: ${cut.content?.[0]?.text}`);
  await new Promise(resolve => setTimeout(resolve, 1000));
  const arrived = (await typed()).filter(code => code === KEY_J).length;
  assert.ok(arrived < text.length, `the typing stopped at the person's key: ${arrived} of ${text.length} characters arrived`);
});
