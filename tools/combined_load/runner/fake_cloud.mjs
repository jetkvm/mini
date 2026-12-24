import { execFileSync } from 'node:child_process';
import { createHash, generateKeyPairSync, randomBytes, sign } from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const CLIENT_ID = 'combined-load.apps.googleusercontent.com';
const GOOGLE_ISSUER = 'https://accounts.google.com';
const WEBSOCKET_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
const base64url = value => Buffer.from(value).toString('base64url');
const NAME_PAGE = /^(\/v\/[^/]+)?\/devices\/[^/]+\/setup$/;

const TEST_CA = fileURLToPath(new URL('../../../frontend/jetkvm-ui/e2e/mini/mock-cloud-ca', import.meta.url));

export function serverCertificate(urlHost) {
  const host = urlHost.replace(/^\[(.*)\]$/, '$1');
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'combined-load-'));
  const file = name => path.join(directory, name);
  const certificate = (name, issuer, curve, subject, options) => execFileSync('openssl', ['req', '-new', '-x509', '-noenc',
    '-days', '2', '-newkey', 'ec', '-pkeyopt', `ec_paramgen_curve:${curve}`, '-keyout', file(`${name}.key`),
    '-out', file(`${name}.pem`), '-subj', `/CN=${subject}`, '-CA', `${issuer}.pem`, '-CAkey', `${issuer}.key`,
    ...options.flatMap(option => (option.startsWith('-') ? [option] : ['-addext', option]))], { stdio: ['ignore', 'ignore', 'pipe'] });
  try {
    certificate('intermediate', TEST_CA, 'P-384', 'JetKVM combined load intermediate',
      ['basicConstraints=critical,CA:TRUE,pathlen:0', 'keyUsage=critical,keyCertSign']);
    certificate('server', file('intermediate'), 'P-256', host, ['-sha384',
      `subjectAltName=${net.isIP(host) ? 'IP' : 'DNS'}:${host}`, 'basicConstraints=critical,CA:FALSE',
      'keyUsage=critical,digitalSignature', 'extendedKeyUsage=serverAuth']);
    return {
      key: fs.readFileSync(file('server.key'), 'utf8'),
      cert: fs.readFileSync(file('server.pem'), 'utf8') + fs.readFileSync(file('intermediate.pem'), 'utf8'),
    };
  } catch (error) {
    throw new Error(`the cloud's certificate needs the openssl command, 3.0 or later: ${error.message}`);
  } finally {
    fs.rmSync(directory, { recursive: true, force: true });
  }
}

export function startFakeCloud(jwksUrl, { tls = true } = {}) {
  const { hostname, port } = new URL(jwksUrl);
  const { privateKey, publicKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });
  const kid = randomBytes(8).toString('hex');
  const { n, e } = publicKey.export({ format: 'jwk' });
  const jwks = JSON.stringify({ keys: [{ kty: 'RSA', alg: 'RS256', use: 'sig', kid, n, e }] });

  let tempToken = null;     // given to the Mini with the login, exchanged once
  let secretToken = null;   // the Mini's own token after the exchange
  let socket = null;        // the Mini's WebSocket
  let socketAt = null;      // when the cloud accepted it
  let heardAt = 0;          // when the Mini last sent something on it
  let handshakes = 0;       // TLS handshakes that the Mini completed
  let handshakeMs = null;   // the last one, from the TCP connection to its end
  let problem = null;       // why the Mini's last request did not get to the cloud
  let keyFetches = 0;       // answers with the key set
  let tokenExchanges = 0;   // adoption tokens that were exchanged
  let sockets = 0;          // WebSockets of the Mini that were accepted
  let appVersion = null;    // the version that the Mini's newest WebSocket named
  let toBrowser = null;     // takes the Mini's answer and candidates of the session that session() relays
  let issuer = null;        // the oidcIssuer of the token answer; null sends none
  let discoveries = 0;      // answers with the discovery document of another issuer

  const login = ({ iss = issuer ?? GOOGLE_ISSUER, sub = 'combined-load' } = {}) => {
    const now = Math.floor(Date.now() / 1000);
    const head = `${base64url(JSON.stringify({ alg: 'RS256', kid, typ: 'JWT' }))}.` +
      base64url(JSON.stringify({ iss, aud: CLIENT_ID, sub, iat: now, exp: now + 3600 }));
    return `${head}.${base64url(sign('sha256', Buffer.from(head), privateKey))}`;
  };
  const adoption = () => {
    tempToken = randomBytes(16).toString('hex');
    problem = null;
    return { token: tempToken, oidcGoogle: login() };
  };
  const sendText = text => {
    const payload = Buffer.from(text);
    let header;
    if (payload.length < 126) {
      header = Buffer.from([0x81, payload.length]);
    } else if (payload.length < 65536) {
      header = Buffer.from([0x81, 126, 0, 0]);
      header.writeUInt16BE(payload.length, 2);
    } else {
      header = Buffer.alloc(10);
      header[0] = 0x81;
      header[1] = 127;
      header.writeBigUInt64BE(BigInt(payload.length), 2);
    }
    socket.write(Buffer.concat([header, payload]));
  };

  const uncounted = new WeakMap();
  const fromTheMini = request => {
    const ms = uncounted.get(request.socket);
    if (ms === undefined) return;
    uncounted.delete(request.socket);
    handshakes++;
    handshakeMs = ms;
  };

  const json = (response, status, body) => {
    response.writeHead(status, { 'Content-Type': 'application/json' });
    response.end(JSON.stringify(body));
  };
  const withoutTls = request => {
    if (!tls || request.socket.encrypted) return false;
    problem = `the Mini asked for ${request.method} ${request.url} without TLS: its build fetches the keys over http`;
    return true;
  };
  const answer = (request, response) => {
    const { pathname, searchParams } = new URL(request.url, 'http://localhost');
    const issuerPath = issuer && issuer !== GOOGLE_ISSUER ? new URL(issuer).pathname.replace(/\/$/, '') : null;
    const page = request.method === 'GET' && (pathname === '/signup' || NAME_PAGE.test(pathname));
    if (!page) fromTheMini(request);
    else uncounted.delete(request.socket);
    if (withoutTls(request)) {
      json(response, 400, { message: 'This cloud takes https only' });
    } else if (page && pathname === '/signup') {
      const returnTo = searchParams.get('returnTo');
      if (!URL.canParse(returnTo ?? '')) return json(response, 400, { message: 'No returnTo' });
      const { token, oidcGoogle } = adoption();
      const adopt = new URL(returnTo);
      adopt.searchParams.set('tempToken', token);
      adopt.searchParams.set('deviceId', searchParams.get('deviceId') ?? '');
      adopt.searchParams.set('oidcGoogle', oidcGoogle);
      response.writeHead(302, { Location: adopt.toString(), 'Cache-Control': 'no-store' }).end();
    } else if (page) {
      response.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
      response.end('<!doctype html><title>Name your device</title>');
    } else if (request.method === 'GET' && issuerPath !== null && pathname === `${issuerPath}/.well-known/openid-configuration`) {
      discoveries++;
      json(response, 200, { issuer, jwks_uri: `${issuer.replace(/\/$/, '')}/jwks` });
    } else if (request.method === 'GET' && (pathname === '/oidc/jwks' || (issuerPath !== null && pathname === `${issuerPath}/jwks`))) {
      keyFetches++;
      response.writeHead(200, { 'Content-Type': 'application/json' });
      response.end(jwks);
    } else if (request.method === 'POST' && pathname === '/devices/token') {
      let body = '';
      request.on('data', chunk => { body += chunk; });
      request.on('end', () => {
        if (!tempToken || JSON.parse(body || '{}').tempToken !== tempToken) return json(response, 404, { message: 'Device not found' });
        tempToken = null;
        tokenExchanges++;
        secretToken = randomBytes(20).toString('hex');
        json(response, 200, { secretToken, googleClientId: CLIENT_ID, ...(issuer === null ? {} : { oidcIssuer: issuer }) });
      });
    } else if (request.method === 'DELETE' && /^\/devices\/[^/]+$/.test(pathname)) {
      if (!secretToken || request.headers.authorization !== `Bearer ${secretToken}`) return json(response, 404, { message: 'Device not found' });
      secretToken = null;
      response.writeHead(204).end();
    } else {
      json(response, 404, { message: 'Not found' });
    }
  };

  const upgrade = (request, connection) => {
    connection.on('error', () => {});
    const key = request.headers['sec-websocket-key'];
    fromTheMini(request);
    if (withoutTls(request) || !key || !secretToken || request.headers.authorization !== `Bearer ${secretToken}`) return connection.destroy();
    const accept = createHash('sha1').update(key + WEBSOCKET_GUID).digest('base64');
    connection.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n' +
      `Sec-WebSocket-Accept: ${accept}\r\n\r\n`);
    socket?.destroy();
    socket = connection;
    socketAt = heardAt = Date.now();
    sockets++;
    appVersion = request.headers['x-app-version'] ?? null;
    let buffer = Buffer.alloc(0);
    let fragments = [];   // the frames of a message that the Mini sends in parts, as it does with an answer
    connection.on('data', chunk => {
      heardAt = Date.now();
      buffer = Buffer.concat([buffer, chunk]);
      for (;;) {
        if (buffer.length < 2) return;
        const short = buffer[1] & 0x7f;
        const lengthBytes = short === 126 ? 2 : short === 127 ? 8 : 0;
        if (buffer.length < 2 + lengthBytes + 4) return;
        const length = short === 126 ? buffer.readUInt16BE(2) : short === 127 ? Number(buffer.readBigUInt64BE(2)) : short;
        const start = 2 + lengthBytes + 4;
        if (buffer.length < start + length) return;
        const mask = buffer.subarray(start - 4, start);
        const payload = Buffer.from(buffer.subarray(start, start + length).map((byte, i) => byte ^ mask[i % 4]));
        const opcode = buffer[0] & 0x0f;
        const last = (buffer[0] & 0x80) !== 0;
        buffer = buffer.subarray(start + length);
        if (opcode === 0x9 && payload.length < 126) connection.write(Buffer.concat([Buffer.from([0x8a, payload.length]), payload]));
        if (opcode === 0x8) return connection.destroy();
        if (opcode > 0x2) continue;
        fragments.push(payload);
        if (!last) continue;
        const text = Buffer.concat(fragments).toString('utf8');
        fragments = [];
        let message = null;
        try {
          message = JSON.parse(text);
        } catch {
        }
        if (message?.type === 'answer' || message?.type === 'new-ice-candidate') toBrowser?.({ type: message.type, data: message.data });
      }
    });
    connection.on('close', () => { if (socket === connection) socket = null; });
  };

  const plainServer = http.createServer(answer);
  const tlsServer = https.createServer(serverCertificate(hostname), answer);
  for (const server of [plainServer, tlsServer]) server.on('upgrade', upgrade);
  const connections = new Map();   // the open TCP connections, by the client's address and port, and when each came
  const peer = connection => `${connection.remoteAddress} ${connection.remotePort}`;
  tlsServer.on('secureConnection', connection => {
    uncounted.set(connection, Date.now() - connections.get(peer(connection))?.at);
  });
  tlsServer.on('tlsClientError', error => { problem = `a TLS handshake with the Mini failed: ${error.message}`; });
  const listener = net.createServer(connection => {
    const client = peer(connection);
    connections.set(client, { connection, at: Date.now() });
    connection.on('close', () => connections.delete(client));
    connection.on('error', () => {});
    connection.once('data', first => {
      connection.pause();
      connection.unshift(first);
      (first[0] === 0x16 ? tlsServer : plainServer).emit('connection', connection);
      process.nextTick(() => connection.resume());
    });
  });

  const pinger = setInterval(() => { if (socket?.writable) socket.write(Buffer.from([0x89, 0x00])); }, 1000);
  const SILENT_MS = 5000;

  listener.listen(Number(port));
  const url = `${tls ? 'https' : 'http'}://${hostname}:${port}`;
  return {
    url,
    signInPage(deviceId, miniUrl, state) {
      const returnTo = new URL(miniUrl);
      returnTo.pathname = '/adopt';
      returnTo.search = '';
      returnTo.hash = '';
      returnTo.searchParams.set('state', state);
      return `${url}/signup?deviceId=${deviceId}&returnTo=${encodeURIComponent(returnTo.toString())}`;
    },
    isNamePage: pathname => NAME_PAGE.test(pathname),
    adoption,
    login,
    useIssuer: value => { issuer = value; },
    connected: () => socket !== null && Date.now() - heardAt < SILENT_MS,
    socketAt: () => socketAt,
    handshakes: () => ({ handshakes, handshakeMs }),
    asked: () => ({ keyFetches, discoveries, tokenExchanges, sockets, appVersion }),
    session(browser) {
      toBrowser = browser;
      const toMini = (type, data) => {
        if (!socket) throw new Error('the Mini has no socket at the cloud');
        sendText(JSON.stringify({ type, data }));
      };
      return {
        offer: (sd, iceServers = [], token = login()) => toMini('offer', { sd, ip: socket?.remoteAddress ?? '', iceServers, OidcGoogle: token }),
        candidate: data => toMini('new-ice-candidate', data),
        close: () => { if (toBrowser === browser) toBrowser = null; },
      };
    },
    drop: () => { socket?.destroy(); },
    problem: () => problem,
    close: () => { clearInterval(pinger); for (const { connection } of connections.values()) connection.destroy(); listener.close(); },
  };
}
