import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import http from 'node:http';
import { test } from 'node:test';
import { connect } from '../lib/mini.mjs';

const PASSWORD = 'ExternalAddress123';
// TEST-NET-3 (RFC 5737): never an address of the bench's Mini.
const NAT_ADDRESS = '203.0.113.7';

// Sends `text` as one masked client frame.
function sendText(socket, text) {
  const payload = Buffer.from(text);
  const length = payload.length;
  assert.ok(length < 65536);
  const header = length < 126 ? Buffer.from([0x81, 0x80 | length])
    : Buffer.from([0x81, 0x80 | 126, length >> 8, length & 0xff]);
  const mask = crypto.randomBytes(4);
  const masked = Buffer.from(payload.map((byte, i) => byte ^ mask[i % 4]));
  socket.write(Buffer.concat([header, mask, masked]));
}

// Calls onText(text) for each unfragmented text frame the server sends.
function readTexts(socket, head, onText) {
  let buffer = head;
  const parse = () => {
    for (;;) {
      if (buffer.length < 2) return;
      let length = buffer[1] & 0x7f;
      let offset = 2;
      if (length === 126) {
        if (buffer.length < 4) return;
        length = buffer.readUInt16BE(2);
        offset = 4;
      } else if (length === 127) {
        if (buffer.length < 10) return;
        length = Number(buffer.readBigUInt64BE(2));
        offset = 10;
      }
      if (buffer.length < offset + length) return;
      if ((buffer[0] & 0x0f) === 0x1) onText(buffer.subarray(offset, offset + length).toString());
      buffer = buffer.subarray(offset + length);
    }
  };
  socket.on('data', chunk => {
    buffer = Buffer.concat([buffer, chunk]);
    parse();
  });
  parse();
}

// Opens the signaling WebSocket with this Host and a matching Origin, sends
// the offer and returns the SDP of the Mini's answer.
function answerFor(url, host, cookie, offer) {
  return new Promise((resolve, reject) => {
    const request = http.request({
      host: url.hostname, port: url.protocol === 'http:' && url.port ? url.port : 80, path: '/webrtc/signaling/client',
      agent: false, timeout: 10_000,
      headers: {
        Host: host, Origin: `http://${host}`, Cookie: cookie, Connection: 'Upgrade', Upgrade: 'websocket',
        'Sec-WebSocket-Version': '13', 'Sec-WebSocket-Key': crypto.randomBytes(16).toString('base64'),
      },
    });
    request.on('response', response => {
      response.resume();
      reject(new Error(`Host ${host}: the Mini answered ${response.statusCode} to the upgrade`));
    });
    request.on('upgrade', (response, socket, head) => {
      const timer = setTimeout(() => {
        socket.destroy();
        reject(new Error(`Host ${host}: no answer in 20 s`));
      }, 20_000);
      readTexts(socket, head, text => {
        const message = text.startsWith('{') ? JSON.parse(text) : null;
        if (message?.type !== 'answer') return;
        clearTimeout(timer);
        socket.destroy();
        resolve(JSON.parse(Buffer.from(message.data, 'base64').toString()).sdp);
      });
      const sd = Buffer.from(JSON.stringify({ type: 'offer', sdp: offer })).toString('base64');
      sendText(socket, JSON.stringify({ type: 'offer', data: { sd } }));
    });
    request.on('timeout', () => request.destroy(new Error(`Host ${host}: no answer to the upgrade`)));
    request.on('error', reject);
    request.end();
  });
}

// { address, port, type } of each component-1 UDP candidate of the SDP.
const candidates = sdp => sdp.split('\r\n')
  .map(line => line.match(/^a=candidate:\S+ 1 udp \d+ (\S+) (\d+) typ (\w+)/i))
  .filter(Boolean)
  .map(([, address, port, type]) => ({ address, port: Number(port), type }));
const ipv4 = address => /^\d+\.\d+\.\d+\.\d+$/.test(address);

// A page opened through a 1:1 NAT sends the NAT's address as Host. No NAT is
// needed here: the Host header alone names the address.
test('an answer to a page opened at an address that is not on the Mini also offers that address', { timeout: 180_000 }, async t => {
  const mini = await connect();
  const url = new URL(mini.url);
  let password = false;
  t.after(async () => {
    try {
      if (password) {
        assert.equal(await mini.http('/auth/login-local', { method: 'POST', body: { password: PASSWORD } }), 200);
        assert.equal(await mini.http('/auth/local-password', { method: 'DELETE', body: { password: PASSWORD } }), 200);
      }
    } finally {
      await mini.close();
    }
  });
  // A blank page: mini.page records the data channels it creates.
  const blank = await mini.page.context().browser().newPage();
  const offer = await blank.evaluate(async () => {
    const pc = new RTCPeerConnection();
    pc.addTransceiver('video', { direction: 'recvonly' });
    pc.addTransceiver('audio', { direction: 'sendrecv' });
    pc.createDataChannel('rpc');
    await pc.setLocalDescription(await pc.createOffer());
    const sdp = pc.localDescription.sdp;
    pc.close();
    return sdp;
  }).finally(() => blank.close());

  // Without a password the Mini answers only its own names (DNS rebinding
  // guard), so the NAT's address needs a login.
  password = true;
  assert.equal(await mini.http('/auth/password-local', { method: 'POST', body: { password: PASSWORD } }), 201);
  const login = (await mini.page.context().cookies(mini.url)).find(entry => ['authToken', '__Secure-authToken'].includes(entry.name));
  assert.ok(login, 'the browser that set the password has the login cookie');
  const cookie = `authToken=${login.value}`;

  const own = candidates(await answerFor(url, url.hostname, cookie, offer));
  const hosts = own.filter(candidate => candidate.type === 'host' && ipv4(candidate.address));
  if (process.env.JETKVM_ICE_UDP_MIN && process.env.JETKVM_ICE_UDP_MAX) {
    const min = Number(process.env.JETKVM_ICE_UDP_MIN);
    const max = Number(process.env.JETKVM_ICE_UDP_MAX);
    for (const candidate of own.filter(candidate => candidate.type === 'host')) {
      assert.ok(candidate.port >= min && candidate.port <= max,
        `host candidate port ${candidate.port} is within ${min}-${max}`);
    }
  }
  assert.ok(hosts.length > 0, `the answer has an IPv4 host candidate: ${JSON.stringify(own)}`);
  assert.deepEqual(own.filter(candidate => candidate.type === 'srflx'), [], 'the Mini\'s own address adds no candidate');

  for (const host of [NAT_ADDRESS, `${NAT_ADDRESS}:8080`]) {
    const answer = candidates(await answerFor(url, host, cookie, offer));
    const added = answer.filter(candidate => candidate.type === 'srflx');
    assert.deepEqual(added, answer.filter(candidate => candidate.type === 'host' && ipv4(candidate.address))
      .map(({ port }) => ({ address: NAT_ADDRESS, port, type: 'srflx' })), `Host ${host}`);
    assert.ok(added.length > 0, `Host ${host}: the answer offers ${NAT_ADDRESS}`);
  }

  for (const host of ['kvm.bench.example', '127.0.0.1:8080']) {
    const answer = candidates(await answerFor(url, host, cookie, offer));
    assert.deepEqual(answer.filter(candidate => candidate.type === 'srflx'), [], `Host ${host} adds no candidate`);
  }
});
