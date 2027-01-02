// A VNC viewer (RFB 3.8) that checks what it gets.
import crypto from 'node:crypto';
import net from 'node:net';
import zlib from 'node:zlib';

const RAW = 0;
const TIGHT = 7;
const ZRLE = 16;
const H264 = 50;
const DESKTOP_SIZE = -223;
const QUALITY_8 = -24;
const TIGHT_JPEG = 0x90;
const CONNECT_TIMEOUT_MS = 15_000;

// What each kind of viewer asks for, in its order.
export const VIEWERS = {
  h264: [H264, TIGHT, QUALITY_8, DESKTOP_SIZE],
  jpeg: [TIGHT, ZRLE, QUALITY_8, DESKTOP_SIZE],
  zrle: [ZRLE, RAW, DESKTOP_SIZE],
  raw: [RAW, DESKTOP_SIZE],
};

function passwordResponse(password, challenge) {
  const key = Buffer.alloc(8);
  Buffer.from(password, 'latin1').copy(key, 0, 0, 8);
  for (let i = 0; i < key.length; i++) {
    let reversed = 0;
    for (let bit = 0; bit < 8; bit++) reversed |= ((key[i] >> bit) & 1) << (7 - bit);
    key[i] = reversed;
  }
  const cipher = crypto.createCipheriv('des-ede3-ecb', Buffer.concat([key, key, key]), null);
  cipher.setAutoPadding(false);
  return Buffer.concat([cipher.update(challenge), cipher.final()]);
}

function byteReader(socket) {
  const chunks = [];
  let buffered = 0;
  let wanted = null;
  let failure = null;
  const serve = () => {
    if (!wanted) return;
    if (buffered < wanted.count) {
      if (!failure) return;
      const { reject } = wanted;
      wanted = null;
      reject(failure);
      return;
    }
    const all = chunks.length === 1 ? chunks[0] : Buffer.concat(chunks);
    const { count, resolve } = wanted;
    wanted = null;
    chunks.length = 0;
    buffered = all.length - count;
    if (buffered > 0) chunks.push(all.subarray(count));
    resolve(all.subarray(0, count));
  };
  socket.on('data', chunk => {
    chunks.push(chunk);
    buffered += chunk.length;
    serve();
  });
  const end = error => {
    failure ??= error ?? new Error('the Mini closed the VNC connection');
    serve();
  };
  socket.on('error', end);
  socket.on('close', () => end());
  return count => new Promise((resolve, reject) => {
    wanted = { count, resolve, reject };
    serve();
  });
}

// One 64x64 tile (RFC 6143, 7.7.6) of 3-byte pixels; returns the bytes read.
function zrleTile(data, start, width, height, put) {
  let at = start;
  const pixel = () => {
    const value = data.readUIntLE(at, 3);
    at += 3;
    return value;
  };
  const run = () => {
    let length = 1;
    while (data[at] === 255) length += data[at++];
    return length + data[at++];
  };
  const type = data[at++];
  const count = width * height;
  let done = 0;
  if (type === 0) {
    while (done < count) put(done++, pixel());
  } else if (type === 1) {
    const color = pixel();
    while (done < count) put(done++, color);
  } else if (type <= 16) {
    const palette = Array.from({ length: type }, pixel);
    const bits = type === 2 ? 1 : type <= 4 ? 2 : 4;
    for (let y = 0; y < height; y++) {
      for (let x = 0; x < width; x++) {
        put(done++, palette[(data[at + ((x * bits) >> 3)] >> (8 - bits - ((x * bits) & 7))) & ((1 << bits) - 1)]);
      }
      at += Math.ceil((width * bits) / 8);
    }
  } else if (type === 128) {
    while (done < count) {
      const color = pixel();
      for (let left = run(); left > 0; left--) put(done++, color);
    }
  } else if (type >= 130) {
    const palette = Array.from({ length: type - 128 }, pixel);
    while (done < count) {
      const index = data[at++];
      for (let left = index & 128 ? run() : 1; left > 0; left--) put(done++, palette[index & 127]);
    }
  } else {
    throw new Error(`unknown ZRLE tile type ${type}`);
  }
  if (done !== count) throw new Error(`a ZRLE tile of ${count} pixels holds ${done}`);
  return at - start;
}

// The whole output of a zlib stream that goes on in the next rectangle.
function inflater() {
  const stream = zlib.createInflate();
  let failure = null;
  const chunks = [];
  stream.on('data', chunk => chunks.push(chunk));
  stream.on('error', error => { failure = error; });
  return async input => {
    await new Promise(resolve => {
      stream.once('error', resolve);
      stream.write(input, () => stream.flush(zlib.constants.Z_SYNC_FLUSH, () => {
        stream.off('error', resolve);
        resolve();
      }));
    });
    if (failure) throw failure;
    const output = Buffer.concat(chunks);
    chunks.length = 0;
    return output;
  };
}

/**
 * Signs in and asks for picture after picture. Returns { stats, picture, key,
 * pointer, close }. stats() has { connected, updates, bytes, encoding, width,
 * height, resets, error }; picture() is the last JPEG, or the screen as 3-byte
 * pixels (blue first) of a ZRLE or raw viewer. `decode: false` reads pictures
 * without a check of their content, to measure the rate.
 */
export async function connectViewer({ host, port = 5900, password, encodings, decode = true }) {
  const socket = net.connect({ host, port });
  socket.setNoDelay(true);
  const read = byteReader(socket);
  const stats = { connected: false, updates: 0, bytes: 0, encoding: null, width: 0, height: 0, resets: 0, error: null };
  const timer = setTimeout(() => socket.destroy(new Error(`no VNC session in ${CONNECT_TIMEOUT_MS} ms`)), CONNECT_TIMEOUT_MS);
  const inflate = inflater();
  let screen = null;
  let jpeg = null;

  const request = incremental => {
    const message = Buffer.alloc(10);
    message[0] = 3;
    message[1] = incremental ? 1 : 0;
    message.writeUInt16BE(stats.width, 6);
    message.writeUInt16BE(stats.height, 8);
    socket.write(message);
  };
  const resize = (width, height) => {
    Object.assign(stats, { width, height });
    screen = Buffer.alloc(width * height * 3);
  };

  const handshake = async () => {
    const version = (await read(12)).toString('latin1');
    if (version !== 'RFB 003.008\n') throw new Error(`unexpected VNC greeting ${JSON.stringify(version)}`);
    socket.write(version);
    const types = await read((await read(1))[0]);
    if (!types.equals(Buffer.from([2]))) throw new Error(`the Mini offers the security types ${[...types]}`);
    socket.write(Buffer.from([2]));
    socket.write(passwordResponse(password, await read(16)));
    if ((await read(4)).readUInt32BE() !== 0) {
      throw new Error(`VNC sign-in failed: ${await read((await read(4)).readUInt32BE())}`);
    }
    socket.write(Buffer.from([1]));
    const init = await read(24);
    resize(init.readUInt16BE(0), init.readUInt16BE(2));
    await read(init.readUInt32BE(20));
    const message = Buffer.alloc(4 + 4 * encodings.length);
    message[0] = 2;
    message.writeUInt16BE(encodings.length, 2);
    encodings.forEach((encoding, index) => message.writeInt32BE(encoding, 4 + 4 * index));
    socket.write(message);
    request(false);
    stats.connected = true;
    clearTimeout(timer);
  };

  const rectangle = async () => {
    const header = await read(12);
    const [left, top, width, height] = [0, 2, 4, 6].map(at => header.readUInt16BE(at));
    const encoding = header.readInt32BE(8);
    const put = (index, color) => screen.writeUIntLE(color, ((top + Math.floor(index / width)) * stats.width + left + (index % width)) * 3, 3);
    if (encoding === DESKTOP_SIZE) {
      resize(width, height);
      return false;
    }
    if (left + width > stats.width || top + height > stats.height) throw new Error('a rectangle is outside the screen');
    if (encoding === TIGHT) {
      const control = (await read(1))[0];
      if (control !== TIGHT_JPEG) throw new Error(`a Tight rectangle is not a JPEG: control ${control}`);
      let length = 0;
      for (let shift = 0; shift <= 14; shift += 7) {
        const part = (await read(1))[0];
        length |= (shift === 14 ? part : part & 0x7f) << shift;
        if (!(part & 0x80)) break;
      }
      jpeg = Buffer.from(await read(length));
      stats.bytes += length;
      stats.encoding = 'jpeg';
    } else if (encoding === H264) {
      const lengths = await read(8);
      const data = await read(lengths.readUInt32BE(0));
      const reset = (lengths.readUInt32BE(4) & 1) !== 0;
      const first = data.indexOf(Buffer.from([0, 0, 1]));
      if (reset && (data[first + 3] & 0x1f) !== 7) throw new Error('an H.264 stream does not start with its parameters');
      if (stats.updates === 0 && !reset) throw new Error('the first H.264 picture does not reset the decoder');
      stats.resets += reset ? 1 : 0;
      stats.bytes += data.length;
      stats.encoding = 'h264';
    } else if (encoding === ZRLE) {
      const data = await read((await read(4)).readUInt32BE());
      stats.bytes += data.length;
      stats.encoding = 'zrle';
      if (decode) {
        const tile = await inflate(data);
        if (width > 64 || height > 64) throw new Error('a ZRLE rectangle has more than one tile');
        const used = zrleTile(tile, 0, width, height, put);
        if (used !== tile.length) throw new Error(`a ZRLE tile has ${tile.length} bytes, and ${used} of them are used`);
      }
    } else if (encoding === RAW) {
      const data = await read(width * height * 4);
      stats.bytes += data.length;
      stats.encoding = 'raw';
      if (decode) for (let i = 0; i < width * height; i++) put(i, data.readUIntLE(i * 4, 3));
    } else {
      throw new Error(`unexpected VNC encoding ${encoding}`);
    }
    return true;
  };

  const done = (async () => {
    try {
      await handshake();
      for (;;) {
        const header = await read(4);
        if (header[0] !== 0) throw new Error(`unexpected VNC message ${header[0]}`);
        let pictures = 0;
        for (let left = header.readUInt16BE(2); left > 0; left--) pictures += (await rectangle()) ? 1 : 0;
        stats.updates += pictures > 0 ? 1 : 0;
        request(pictures > 0);
      }
    } catch (error) {
      stats.error ??= error.message;
    } finally {
      clearTimeout(timer);
      stats.connected = false;
      socket.destroy();
    }
  })();
  while (!stats.connected && stats.error === null) await new Promise(resolve => setTimeout(resolve, 20));
  if (!stats.connected) throw new Error(stats.error);

  const send = (type, size, fill) => {
    const message = Buffer.alloc(size);
    message[0] = type;
    fill(message);
    socket.write(message);
  };
  return {
    stats: () => ({ ...stats, at: Date.now() }),
    picture: () => jpeg ?? Buffer.from(screen),
    key: (keysym, down) => send(4, 8, message => {
      message[1] = down ? 1 : 0;
      message.writeUInt32BE(keysym, 4);
    }),
    pointer: (x, y, buttons) => send(5, 6, message => {
      message[1] = buttons;
      message.writeUInt16BE(x, 2);
      message.writeUInt16BE(y, 4);
    }),
    close: async () => {
      stats.error ??= 'closed by the test';
      socket.destroy();
      await done;
    },
  };
}

/** Turns VNC on with a password of this run. restore() needs an open session. */
export async function vncServer(mini) {
  const before = await mini.rpc('getVNCState');
  if (before.vncPassword) throw new Error('the Mini has a VNC password that this test cannot put back; remove it first');
  const password = crypto.randomBytes(6).toString('base64url');
  await mini.rpc('setVNCPassword', { password });
  const state = await mini.rpc('setVNCEnabled', { enabled: true });
  const host = new URL(mini.url).hostname.replace(/^\[|\]$/g, '');
  return {
    state,
    password,
    connect: (encodings, options) => connectViewer({ host, port: state.port, password, encodings, ...options }),
    restore: () => mini.rpc('setVNCPassword', { password: '' }),
  };
}
