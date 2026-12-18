import assert from 'node:assert/strict';
import { test } from 'node:test';
import { seededBytes, sha256 } from '../../combined_load/runner/content.mjs';
import { connect, until } from '../lib/mini.mjs';
import { hostTestUsb } from '../lib/usb.mjs';

test('a TF image download excludes a mount and releases the card on disconnect', { timeout: 180_000 }, async t => {
  const mini = await connect();
  const filename = `UEFI + logs ${Date.now()}%.img`;
  const second = `other-${filename}`;
  const image = seededBytes(182, 16 * 1024 * 1024);
  const url = new URL('/storage/files/download', mini.url);
  url.searchParams.set('filename', filename);
  const controller = new AbortController();
  const idle = () => until(() => mini.rpc('getStorageState'), state => !state.exporting, 30);
  let restoreUsb;
  t.after(async () => {
    controller.abort();
    try {
      await idle();
      await mini.rpc('unmountImage').catch(() => undefined);
      await mini.rpc('deleteStorageFile', { filename }).catch(() => undefined);
      await mini.rpc('deleteStorageFile', { filename: second }).catch(() => undefined);
      await mini.rpc('deleteStorageFile', { filename: second + '.incomplete' }).catch(() => undefined);
      await restoreUsb?.();
    } finally {
      await mini.close();
    }
  });
  restoreUsb = await hostTestUsb(mini);
  const { dataChannel } = await mini.rpc('startStorageFileUpload', { filename, size: image.length });
  const upload = await fetch(new URL(`/storage/upload?uploadId=${encodeURIComponent(dataChannel)}`, mini.url), {
    method: 'POST', body: image, signal: AbortSignal.timeout(60_000),
  });
  assert.equal(upload.status, 200, await upload.text());
  const mount = () => mini.rpc('mountWithStorage', { filename, mode: 'Disk' });
  await mount();
  const refused = await fetch(url);
  assert.equal(refused.status, 409, await refused.text());
  await mini.rpc('unmountImage');

  const idleUpload = await mini.rpc('startStorageFileUpload', { filename: second, size: 512 });
  assert.equal((await mini.rpc('getStorageState')).exportAvailable, true);
  const paused = await fetch(url, { signal: controller.signal });
  assert.equal(paused.status, 200);
  assert.equal((await mini.rpc('getStorageState')).exporting, true);
  await assert.rejects(mount());
  await assert.rejects(mini.rpc('deleteStorageFile', { filename }));
  await assert.rejects(mini.rpc('startStorageFileUpload', { filename: second, size: 512 }));
  controller.abort();
  await idle();

  const resumed = await fetch(new URL(`/storage/upload?uploadId=${encodeURIComponent(idleUpload.dataChannel)}`, mini.url), {
    method: 'POST', body: seededBytes(1, 512), signal: AbortSignal.timeout(30_000),
  });
  assert.equal(resumed.status, 200, await resumed.text());
  const response = await fetch(url, { signal: AbortSignal.timeout(60_000) });
  assert.equal(response.status, 200);
  assert.equal(Number(response.headers.get('content-length')), image.length);
  assert.equal(sha256(Buffer.from(await response.arrayBuffer())), sha256(image));
  await idle();
  await mount();
});
