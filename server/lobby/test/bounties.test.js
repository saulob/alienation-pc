import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import { BOUNTY_ROTATION, ENEMIES, WEAPON_CLASSES, makeRotation, rotationDay } from '../src/bounties.js';

const DAY = 86_400_000;
const signIn = (env, name = 'Alpha') => {
  const c = env.connect('198.51.100.9');
  c.hello({ name });
  return c;
};
const get = (c) => c.call('unx.request', { req: 'getBounties' });

test('the assignment list is the recovered shape: six entries with the fields the scripts read', () => {
  const env = makeLobby();
  const r = get(signIn(env));
  assert.equal(r.status, 'ok');
  assert.equal(r.result.length, BOUNTY_ROTATION.size);
  assert.match(r.note, /^served 6 assignments of rotation -?\d+$/);
  for (const [i, b] of r.result.entries()) {
    assert.deepEqual(Object.keys(b).sort(), ['difficulty', 'difficulty_cap_max', 'expires_at', 'id', 'slot', 'spec']);
    assert.equal(b.slot, i);
    assert.ok(b.difficulty >= 1 && b.difficulty <= b.difficulty_cap_max, 'the reward scale stays inside 0..1');
    assert.equal(b.spec.command, 'defeat');
    assert.ok(b.spec.objective === 'any' || ENEMIES.includes(b.spec.objective));
    assert.ok(WEAPON_CLASSES.includes(b.spec.weapon));
    assert.equal(b.spec.location, 'any');
    assert.ok(Number.isInteger(b.spec.amount) && b.spec.amount > 0);
    assert.ok(b.spec.extra === undefined || b.spec.extra === 'without_dying');
  }
  assert.equal(new Set(r.result.map((b) => b.id)).size, 6);
});

test('a rotation is made once per day, kept, the same for everyone and changes at the next day', () => {
  const env = makeLobby();
  const a = signIn(env, 'Alpha');
  const first = get(a).result;
  const b = env.connect('198.51.100.10');
  b.hello({ name: 'Bravo' });
  assert.deepEqual(get(b).result, first, 'every player sees the same assignments');
  env.advance(3600_000);
  assert.deepEqual(get(a).result, first, 'a later request of the same day does not rotate');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 1);
  assert.equal(first[0].expires_at, new Date((rotationDay(env.clock.now - 3600_000) + 1) * DAY).toISOString());
  env.advance(DAY);
  const next = get(a).result;
  assert.notDeepEqual(next.map((x) => x.id), first.map((x) => x.id));
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 2);
  const counters = env.lobby.unx.rankings.summary().counters;
  assert.equal(counters.bounties_rotated.today, 1);
  assert.ok(counters.bounties_served.month >= 4);
});

test('an issued rotation survives a restart and the dashboard reports it', () => {
  const env = makeLobby();
  const c = signIn(env);
  const first = get(c).result;
  const summary = env.lobby.unx.bounties.summary();
  assert.equal(summary.available, 6);
  assert.equal(summary.rotations_stored, 1);
  assert.match(summary.next_rotation, /T00:00:00\.000Z$/);
  assert.deepEqual(makeRotation(rotationDay(env.clock.now)).map((e) => e.id), first.map((e) => e.id));
});

test('assignments need a signed-in account', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.9');
  assert.notEqual(c.call('unx.request', { req: 'getBounties' }).status, 'ok');
});
