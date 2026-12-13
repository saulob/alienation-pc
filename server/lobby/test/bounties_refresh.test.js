import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import { BOUNTY_ROTATION, checkEntry, rotationDay } from '../src/bounties.js';

const DAY = 86_400_000;
const get = (c) => c.call('unx.request', { req: 'getBounties' });
const bare = ({ expires_at, ...entry }) => entry;
const ids = (reply) => reply.result.map((e) => e.id);

function client(env, ip = '127.0.0.1') {
  const c = env.connect(ip);
  c.hello({ name: 'Alpha' });
  return c;
}

function justBeforeMidnight(env) {
  env.clock.now = (rotationDay(env.clock.now) + 1) * DAY - 30_000;
}

test('every answer carries the Worker time, and every entry the boundary the client schedules its refresh for', () => {
  const env = makeLobby();
  const reply = get(client(env, '198.51.100.9'));
  assert.equal(reply.now, env.clock.now);
  const boundary = (rotationDay(env.clock.now) + 1) * DAY;
  for (const e of reply.result) assert.equal(Date.parse(e.expires_at), boundary);
});

test('the rotation changes exactly at midnight UTC: a refresh before it repeats the list, one after it brings six new valid assignments', () => {
  const env = makeLobby();
  const c = client(env, '198.51.100.9');
  justBeforeMidnight(env);
  const before = get(c);
  env.advance(29_000);
  assert.deepEqual(get(c).result, before.result, 'still the same rotation one second before the boundary');
  env.advance(1_000);
  const after = get(c);
  assert.equal(after.result.length, BOUNTY_ROTATION.size);
  assert.equal(new Set(ids(after)).size, 6);
  assert.ok(ids(after).every((id) => !ids(before).includes(id)), 'new rotation, new identifiers');
  for (const e of after.result) assert.equal(checkEntry(bare(e)), null);
  assert.equal(Date.parse(after.result[0].expires_at), Date.parse(before.result[0].expires_at) + DAY);
  assert.deepEqual(get(c).result, after.result, 'the new rotation is stable once made');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 2);
});

test('a player who connects after the boundary, or comes back from a network failure across it, gets the current rotation', () => {
  const env = makeLobby();
  const early = client(env, '198.51.100.9');
  justBeforeMidnight(env);
  const old = get(early);
  env.advance(DAY / 2);
  const late = client(env, '198.51.100.10');
  const fresh = get(late);
  assert.ok(ids(fresh).every((id) => !ids(old).includes(id)));
  assert.deepEqual(get(early).result, fresh.result, 'the same rotation for everyone, whenever they ask');
});

test('a player offline for several rotations is served the current one only', () => {
  const env = makeLobby();
  const c = client(env, '198.51.100.9');
  get(c);
  env.advance(5 * DAY);
  const reply = get(c);
  assert.equal(reply.result.length, 6);
  assert.ok(ids(reply).every((id) => id.startsWith(`${rotationDay(env.clock.now)}-`)));
});
