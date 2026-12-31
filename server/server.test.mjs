process.env.POLL_MS = '600';
process.env.OFFLINE_MS = '700';
process.env.MAX_MEMBERS = '3';
import test from 'node:test';
import assert from 'node:assert/strict';
const { createRelay } = await import('./server.mjs');

const { server } = createRelay();
await new Promise((r) => server.listen(0, r));
const base = `http://127.0.0.1:${server.address().port}`;
test.after(() => { server.closeAllConnections(); server.close(); });

async function call(method, path, token, body) {
  const res = await fetch(base + path, {
    method, headers: token ? { Authorization: `Bearer ${token}` } : {}, body: body && JSON.stringify(body),
  });
  return { status: res.status, ...(await res.json()) };
}
const create = (state = [['o:a', '1,1,2,3']]) => call('POST', '/v1/create', null, { name: 'My <Level>', user: 'Host', state });
const join = (code, extra) => call('POST', '/v1/join', null, { code, user: 'Friend', ...extra });
const push = (t, batch, ops, presence) => call('POST', '/v1/push', t, { batch, ops, presence });
const poll = (t, since, mv = 0) => call('GET', `/v1/poll?since=${since}&mv=${mv}`, t);

test('changes reach others, and come back to the sender as a confirmation', async () => {
  const host = await create();
  const friend = await join(host.code.toLowerCase());
  assert.equal(friend.name, 'My Level');
  assert.deepEqual(friend.state, [['o:a', '1,1,2,3']]);
  assert.equal(friend.host, false);
  await push(host.token, 1, [['o:b', '1,2'], ['o:a', null]]);
  assert.deepEqual((await poll(friend.token, 0)).events, [{ ops: [['o:b', '1,2'], ['o:a', null]] }]);
  assert.deepEqual((await poll(host.token, 0)).events, [{ batch: 1 }]);
  assert.deepEqual((await join(host.code)).state, [['o:b', '1,2']]);
});

test('a retried batch is applied once', async () => {
  const host = await create();
  await push(host.token, 1, [['o:a', 'x']]);
  await push(host.token, 1, [['o:a', 'x']]);
  assert.equal((await poll(host.token, 0)).seq, 1);
});

test('a waiting poll wakes up on a change', async () => {
  const host = await create();
  const friend = await join(host.code);
  const { mv } = await poll(friend.token, 0);
  const start = Date.now();
  const waiting = poll(friend.token, 0, mv);
  setTimeout(() => push(host.token, 1, [['o:a', 'new']]), 100);
  assert.equal((await waiting).events.length, 1);
  assert.ok(Date.now() - start < 400);
});

test('someone too far behind gets a full copy', async () => {
  const host = await create();
  for (let i = 1; i <= 5100; i++) await push(host.token, i, [['o:a', String(i)]]);
  const { resync } = await poll(host.token, 3);
  assert.deepEqual(resync, { seq: 5100, lastBatch: 5100, state: [['o:a', '5100']] });
});

test('bad input is refused', async () => {
  const host = await create();
  assert.equal((await push(host.token, 1, [['o:a', '1,1;1,2']])).status, 400);
  assert.equal((await push(host.token, 1, [['__proto__', 'x']])).status, 400);
  assert.equal((await push('nope', 1, [])).status, 401);
  assert.equal((await poll(host.token, -1)).status, 400);
  assert.equal((await call('POST', '/v1/create', null, { state: 5 })).status, 400);
  assert.equal((await poll(host.token, 0)).seq, 0);
});

test('only the host can remove people, and the code changes', async () => {
  const host = await create();
  const friend = await join(host.code);
  assert.equal((await call('POST', '/v1/kick', friend.token, { id: host.id })).status, 403);
  const { code } = await call('POST', '/v1/kick', host.token, { id: friend.id });
  assert.notEqual(code, host.code);
  assert.equal((await poll(friend.token, 0)).status, 401);
  assert.equal((await join(host.code)).status, 404);
  assert.equal((await poll(host.token, 0)).code, code);
});

test('the host gets host powers back after rejoining', async () => {
  const host = await create();
  await call('POST', '/v1/leave', host.token, {});
  assert.equal((await join(host.code, { hostKey: host.token })).host, true);
  assert.equal((await join(host.code, { hostKey: 'guess' })).host, false);
});

test('cursors are shared and cleaned', async () => {
  const host = await create();
  const friend = await join(host.code);
  await push(friend.token, 0, [], { x: 5, y: 1e99, sel: ['o:a', 'bad', 7] });
  const { members } = await poll(host.token, 0);
  assert.deepEqual(members.find((m) => m.id === friend.id).presence, { x: 5, y: 1e7, sel: ['o:a'] });
});

test('sessions have a member limit', async () => {
  const host = await create();
  await join(host.code); await join(host.code);
  assert.equal((await join(host.code)).status, 403);
});

test('guessing codes is slowed down', async () => {
  let last;
  for (let i = 0; i < 25; i++) last = await join('WRONGXXX');
  assert.equal(last.status, 429);
});
