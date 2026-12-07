import assert from 'node:assert/strict';
import { after, before, describe, test } from 'node:test';
import { apiAccess } from '../lib/api.mjs';
import { connect, until } from '../lib/mini.mjs';
import { openSession, videoState } from '../lib/os_services.mjs';
import { senderHost } from '../lib/sender_host.mjs';

const offered = state => state.osServices.connected && state.guestTerminal === true;
const NO_OUTPUT = 'No new output. Call again without input to wait for more.';

// The MCP tool `terminal`: a shell on the host through OS Services, which
// the Mini reads itself. Linux or macOS host.
describe('the terminal tool of the API', () => {
  let mini;
  let host;
  let session;
  let api;
  let skip;
  const step = (name, options, run) => test(name, options, t => (skip ? t.skip(skip) : run(t)));

  before(async () => {
    mini = await connect();
    try {
      host = await senderHost(mini);
      if (host.system === 'windows') {
        skip = `${host.login} runs Windows, and the tests type the commands of a POSIX shell`;
        return;
      }
      session = await openSession(mini, host);
      if (!(await mini.rpc('getOsServicesSettings')).terminal_enabled) {
        await mini.rpc('setOsServicesSettings', { settings: { terminal_enabled: true } });
      }
      await until(() => videoState(mini), offered, 45);
      api = await apiAccess(mini);
    } catch (error) {
      await session?.restore().catch(() => undefined);
      await mini.close().catch(() => undefined);
      throw error;
    }
  }, { timeout: 300_000 });

  after(async () => {
    try {
      await mini.open();
      await mini.rpc('setPersonControl', { held: false }).catch(() => undefined);
      await api?.restore();
      await session?.restore();
    } finally {
      await mini.close();
    }
  }, { timeout: 300_000 });

  const call = async (token, input) => {
    const result = await token.tool('terminal', input === undefined ? {} : { input });
    return { error: result.isError === true, text: result.content?.[0]?.text ?? '' };
  };
  // Sends the command, then reads until the output has `expected`.
  const run = async (token, command, expected, seconds = 30) => {
    let { error, text } = await call(token, `${command}\n`);
    assert.equal(error, false, text);
    const deadline = Date.now() + seconds * 1000;
    while (!expected.test(text)) {
      assert.ok(Date.now() < deadline, `no ${expected} in ${seconds} s; the output ends with ${JSON.stringify(text.slice(-300))}`);
      const more = await call(token, undefined);
      assert.equal(more.error, false, more.text);
      if (more.text !== NO_OUTPUT) text += more.text;
    }
    return text;
  };
  const shellRuns = async pid => (await host.exec(`kill -0 ${pid} 2>/dev/null && echo yes || echo no`)).trim() === 'yes';

  step('a token runs commands in one shell on the host, with no browser session, and reads long output in parts', { timeout: 240_000 }, async t => {
    const view = await api.token('view');
    const control = await api.token('control');
    const tools = async token => (await token.mcp('tools/list')).json.result.tools.map(tool => tool.name);
    assert.ok(!(await tools(view)).includes('terminal'), 'the View role has no terminal');
    assert.ok((await tools(control)).includes('terminal'), 'the Control role has the terminal');
    await mini.leave();

    // The shell computes the marker, so the echo of the command does not have it.
    await run(control, 'echo api_$((6*7))', /api_42/);
    await run(control, 'stty size', /\b50 200\b/);
    await run(control, 'kept=jet', /kept=jet/);
    await run(control, 'echo "value_${kept}_$((1+1))"', /value_jet_2/);

    const started = Date.now();
    const idle = await call(control, undefined);
    const waited = Date.now() - started;
    assert.deepEqual(idle, { error: false, text: NO_OUTPUT });
    assert.ok(waited >= 4500 && waited <= 9000, `a read with no output waits 5 seconds: ${waited} ms`);

    const first = await call(control, 'sleep 3; echo late_$((2+3))\n');
    assert.ok(!first.error && !/late_5/.test(first.text), `the first call returns before the command ends: ${JSON.stringify(first.text)}`);
    const rest = await call(control, undefined);
    assert.match(rest.text, /late_5/, 'the next call waits for the rest');

    // 1,288,895 bytes.
    const flood = await run(control, 'seq 1 200000; echo seq_$((1+1))_done', /seq_2_done/, 60);
    assert.match(flood, /\[Older output was dropped\. This is the newest 16 KB\.\]\n/);
    assert.match(flood, /199999\n200000\n/, 'the last numbers arrived');
    t.diagnostic(`flood: ${flood.length} characters returned`);

    const stopped = await call(control, 'sleep 600\n');
    assert.equal(stopped.error, false, stopped.text);
    const interrupt = await call(control, '\u0003');
    assert.equal(interrupt.error, false, interrupt.text);
    await run(control, 'echo back_$((4+4))', /back_8/);

    const end = await call(control, 'exit\n');
    assert.match(end.text, /\[The session ended: The shell exited\. The next call starts a new session\.\]$/);
    const fresh = await run(control, 'echo "new_${kept}_$((1+2))"', /new__3/);
    assert.doesNotMatch(fresh, /session ended/, 'the end was reported once');
    assert.equal((await call(control, 'exit\n')).error, false);
  });

  step('a person, the settings and a revoked token stop the terminal tool', { timeout: 240_000 }, async () => {
    await mini.open();
    const control = await api.token('control');
    const other = await api.token('control');
    const pid = /shell_pid_(\d+)_/.exec(await run(control, 'echo "shell_pid_$$_"', /shell_pid_\d+_/))[1];
    assert.equal(await shellRuns(pid), true, `the shell ${pid} of the tool runs on the host`);
    const activity = await until(() => mini.events('apiActivity'), events => events.some(event => /in the terminal$/.test(event.action)), 5);
    assert.ok(activity.some(event => event.token === control.name && event.action.startsWith('Ran “echo "shell_pid_$$_"')),
      `the web UI gets the command: ${JSON.stringify(activity.map(event => event.action))}`);

    await mini.rpc('setPersonControl', { held: true });
    const held = await call(control, 'echo held_$((1+1))\n');
    assert.ok(held.error && /A person has control/.test(held.text), `input while a person has control: ${held.text}`);
    const read = await call(control, undefined);
    assert.equal(read.error, false, 'a read while a person has control');
    await mini.rpc('setPersonControl', { held: false });
    const after = await run(control, 'echo free_$((3+3))', /free_6/);
    assert.doesNotMatch(read.text + after, /held_2/, 'the refused input did not reach the shell');

    await run(other, 'echo "same_$$_"', new RegExp(`same_${pid}_`));
    await run(control, 'true', /true/);
    await control.revoke();
    await until(() => shellRuns(pid), runs => !runs, 10);
    const next = await run(other, 'echo "next_$$_"', /next_\d+_/);
    assert.match(next, /^\[The earlier session ended: /, 'the next token learns that the session ended');
    assert.doesNotMatch(next, new RegExp(`next_${pid}_`), 'the next token gets a new shell');
    const second = /next_(\d+)_/.exec(next)[1];

    try {
      await mini.rpc('setOsServicesSettings', { settings: { terminal_enabled: false } });
      await until(() => shellRuns(second), runs => !runs, 20);
      const off = await call(other, 'echo off\n');
      assert.ok(off.error && /turned off in the OS Services settings/.test(off.text) && /Use the screenshot, type_text and press_key tools\.$/.test(off.text),
        `the tool says why it has no terminal and what to use: ${off.text}`);
    } finally {
      await mini.rpc('setOsServicesSettings', { settings: { terminal_enabled: true } });
    }
    await until(() => videoState(mini), offered, 30);
    const again = await run(other, 'echo again_$((5+5))', /again_10/);
    assert.match(again, /^\[The earlier session ended: /, 'the refused call did not take the report of the end');

    const last = /last_(\d+)_/.exec(await run(other, 'echo "last_$$_"', /last_\d+_/))[1];
    await mini.rpc('setApiAccessEnabled', { enabled: false });
    try {
      await until(() => shellRuns(last), runs => !runs, 10);
    } finally {
      await mini.rpc('setApiAccessEnabled', { enabled: true });
    }
  });
});
