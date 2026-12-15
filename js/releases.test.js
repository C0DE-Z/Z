import assert from 'node:assert/strict';
import test from 'node:test';
import { downloads, loadChannels, selectChannels } from './releases.js';

const stable = { tag_name: 'v1.1.27', prerelease: false, published_at: '2026-01-01' };
const dev = { tag_name: 'v1.1.28-dev.56', prerelease: true, published_at: '2026-01-04' };

test('uses the designated stable and newest published beta, ignoring drafts', () => {
  const recent = [
    { ...stable, tag_name: 'v1.1.26', published_at: '2026-01-02' },
    { ...dev, tag_name: 'v1.1.28-dev.55', published_at: '2026-01-03' },
    { ...dev, draft: true, published_at: '2026-01-05' },
    dev,
  ];
  assert.deepEqual(selectChannels(stable, recent), { stable, beta: dev });
});

test('never substitutes a beta as stable or a stable as beta', () => {
  assert.equal(selectChannels(dev, [dev]).stable, undefined);
  assert.equal(selectChannels(stable, [stable]).beta, undefined);
  const legacy = { tag_name: 'Beta-2', prerelease: false };
  assert.deepEqual(selectChannels(legacy, [legacy, stable]), { stable, beta: legacy });
});

test('matches all four published packages and omits incomplete uploads', () => {
  const assets = ['Linux-x64.tar.gz', 'macOS.zip', 'Setup-Windows-x64.exe', 'Windows-x64.zip', 'source.zip']
    .map(name => ({ name: `Z-VideoEditor-${name}`, browser_download_url: name, state: 'uploaded', size: 42 }));
  assert.deepEqual(downloads({ assets }).map(item => item.url), [
    'Setup-Windows-x64.exe', 'Windows-x64.zip', 'macOS.zip', 'Linux-x64.tar.gz',
  ]);
  assets[0].size = 0;
  assets[2].state = 'new';
  assert.deepEqual(downloads({ assets }).map(item => item.platform), ['Windows', 'macOS']);
  assert.deepEqual(downloads({}), []);
});

test('uses the list when latest fails and reports API failures separately', async t => {
  t.mock.method(globalThis, 'fetch', async url => url.endsWith('/latest')
    ? new Response(null, { status: 403 }) : Response.json([dev, stable]));
  const channels = await loadChannels();
  assert.deepEqual(channels.stable.release, stable);
  assert.deepEqual(channels.beta.release, dev);
  globalThis.fetch.mock.mockImplementation(async () => { throw new Error('offline'); });
  const offline = await loadChannels();
  assert.equal(offline.stable.unavailable, true);
  assert.equal(offline.beta.unavailable, true);
});
