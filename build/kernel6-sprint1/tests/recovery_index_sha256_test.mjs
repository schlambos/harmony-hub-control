// Host test for initramfs/recovery-index.html SHA-256 behaviour on a
// non-secure origin (plain http://192.168.76.1, where crypto.subtle is
// undefined): the pure-JS fallback must produce correct hashes and uploads
// must carry a valid X-Sha256 header; an invalid hash must fail closed
// before any fetch.
//
//   node build/kernel6-sprint1/tests/recovery_index_sha256_test.mjs
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const html = readFileSync(new URL('../initramfs/recovery-index.html', import.meta.url), 'utf8');
const script = html.match(/<script>([\s\S]*)<\/script>/)[1];

const elements = {};
function el(id) {
  if (!elements[id])
    elements[id] = { textContent: '', innerHTML: '', value: '', files: [] };
  return elements[id];
}
const fetches = [];
const sandbox = {
  console,
  document: { getElementById: el },
  fetch: async (url, opts = {}) => {
    fetches.push({ url, opts });
    return {
      status: 200,
      text: async () => '{"ok":true}',
      json: async () => ({ layout: 'layout-r', ip: '192.168.76.1', ssh: 'enabled', ssh_key_source: 'mtd4', partitions: [] }),
    };
  },
  crypto: {}, // non-secure origin: no crypto.subtle
  window: {},
};
sandbox.window = sandbox;
vm.createContext(sandbox);
vm.runInContext(script, sandbox);

function expect(cond, msg) {
  if (!cond) {
    console.error('FAIL:', msg);
    process.exit(1);
  }
}
const nodeSha = (buf) => createHash('sha256').update(buf).digest('hex');

// Known-answer vectors, including the padding boundaries, with no subtle.
for (const [name, data] of [
  ['empty', Buffer.alloc(0)],
  ['abc', Buffer.from('abc')],
  ['55-byte', Buffer.alloc(55, 0x61)],
  ['56-byte', Buffer.alloc(56, 0x61)],
  ['63-byte', Buffer.alloc(63, 0x61)],
  ['64-byte', Buffer.alloc(64, 0x61)],
  ['65-byte', Buffer.alloc(65, 0x61)],
  ['1 MiB', Buffer.alloc(1024 * 1024, 0x5a)],
]) {
  const got = await sandbox.sha256Hex(data.buffer.slice(data.byteOffset, data.byteOffset + data.length));
  expect(got === nodeSha(data), `pure-JS SHA-256 ${name}: got ${got}`);
  expect(/^[0-9a-f]{64}$/.test(got), `pure-JS SHA-256 ${name} is 64 hex chars`);
}

// Non-secure-origin upload: /flash/root carries the computed hash header.
const payload = Buffer.from('fake squashfs bytes for hashing');
el('file').files = [{ size: payload.length, arrayBuffer: async () => payload.buffer.slice(payload.byteOffset, payload.byteOffset + payload.length) }];
el('part').value = 'root';
el('sha').value = '';
fetches.length = 0;
await sandbox.doFlash();
const flashFetch = fetches.find((f) => f.url === '/flash/root');
expect(flashFetch, 'doFlash uploads once on a non-secure origin');
expect(flashFetch.opts.headers['X-Sha256'] === nodeSha(payload), 'doFlash sends the pure-JS hash when crypto.subtle is absent');

// Restore upload likewise.
el('stockfile').files = [{ size: payload.length, arrayBuffer: async () => payload.buffer.slice(payload.byteOffset, payload.byteOffset + payload.length) }];
el('stocksha').value = '';
fetches.length = 0;
await sandbox.doRestore();
const restoreFetch = fetches.find((f) => f.url === '/restore-stock');
expect(restoreFetch, 'doRestore uploads once on a non-secure origin');
expect(restoreFetch.opts.headers['X-Sha256'] === nodeSha(payload), 'doRestore sends the pure-JS hash');

// Fail closed: a manually entered invalid hash must not upload anything.
el('sha').value = 'not-a-hash';
fetches.length = 0;
await sandbox.doFlash();
expect(fetches.length === 0, 'invalid SHA-256 fails closed before fetch');
expect(el('out').textContent.includes('refusing to upload'), 'fail-closed message is shown');

console.log('ok: recovery-index pure-JS SHA-256 vectors, non-secure-origin uploads, and fail-closed guard');
