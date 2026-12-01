import { createHash, createPrivateKey, sign } from 'node:crypto';
import fs from 'node:fs';

const KEY_DIRECTORY = new URL('../../../components/jetkvm_ota/test_key/', import.meta.url);

export function testReleaseKey() {
  return {
    ...JSON.parse(fs.readFileSync(new URL('test-release-key.json', KEY_DIRECTORY), 'utf8')),
    publicKey: fs.readFileSync(new URL('test-release-key.asc', KEY_DIRECTORY)),
  };
}

function mpi(octets) {
  let start = 0;
  while (start < octets.length - 1 && octets[start] === 0) start++;
  const value = octets.subarray(start);
  const bits = value.length * 8 - Math.clz32(value[0]) + 24;
  return Buffer.concat([Buffer.from([bits >> 8, bits & 0xff]), value]);
}

const subpacket = (type, value) => Buffer.concat([Buffer.from([value.length + 1, type]), value]);

export function signDetached(data, { signingFingerprint, signingPrivateKey }, createdSeconds = Math.floor(Date.now() / 1000)) {
  const fingerprint = Buffer.from(signingFingerprint, 'hex');
  const created = Buffer.alloc(4);
  created.writeUInt32BE(createdSeconds);
  const hashed = Buffer.concat([subpacket(33, Buffer.concat([Buffer.from([4]), fingerprint])), subpacket(2, created)]);
  const unhashed = subpacket(16, fingerprint.subarray(12));
  const length = n => Buffer.from([n >> 8, n & 0xff]);
  const head = Buffer.concat([Buffer.from([4, 0x00, 22, 10]), length(hashed.length), hashed]);
  const trailer = Buffer.alloc(6);
  trailer.writeUInt8(4, 0);
  trailer.writeUInt8(0xff, 1);
  trailer.writeUInt32BE(head.length, 2);
  const digest = createHash('sha512').update(data).update(head).update(trailer).digest();
  const key = createPrivateKey({
    key: Buffer.concat([Buffer.from('302e020100300506032b657004220420', 'hex'), Buffer.from(signingPrivateKey, 'hex')]),
    format: 'der', type: 'pkcs8',
  });
  const signature = sign(null, digest, key);
  const body = Buffer.concat([head, length(unhashed.length), unhashed, digest.subarray(0, 2),
    mpi(signature.subarray(0, 32)), mpi(signature.subarray(32))]);
  const size = body.length < 192 ? Buffer.from([body.length])
    : Buffer.from([((body.length - 192) >> 8) + 192, (body.length - 192) & 0xff]);
  return Buffer.concat([Buffer.from([0xc0 | 2]), size, body]);
}
