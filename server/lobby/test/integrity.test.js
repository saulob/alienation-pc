import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import { mergeIntegrity, shortId } from '../src/unx.js';

let runs = 0;
const runId = () => (++runs).toString(16).padStart(32, '0');
const ID = '113216523-2026-12-02T19:44:50.68Z-Player-1e9523';

function signIn(env, name = 'Alpha') {
  const c = env.connect('198.51.100.9');
  c.hello({ name });
  c.call('profile.set', { country: 'br' });
  return c;
}
const login = (c, integrity, id = ID) => c.call('unx.request', { req: 'login', data: { character: { id, armor: 'x', level: 3 } },
  client: { country: 'br', statistics: true, integrity }, build: 'CUSA00062-1.06' });
const mission = (c, score = 400) => c.call('unx.request', { req: 'submitMissionEndStats', data: { score, aliens_killed: 5 }, run: runId() });
const stats = (c) => c.call('unx.request', { req: 'countryStatsReport' }).result.current_stats.stats;
const league = (c) => c.call('unx.request', { req: 'getCurrentLeagueGroupData' }).result;

test('the merge lifts unknown, keeps verified and never removes a modified mark', () => {
  assert.equal(mergeIntegrity(4, 0), 0);
  assert.equal(mergeIntegrity(4, 4), 4);
  assert.equal(mergeIntegrity(0, 4), 0);
  assert.equal(mergeIntegrity(0, 0), 0);
  assert.equal(mergeIntegrity(1, 0), 1);
  assert.equal(mergeIntegrity(2, 4) & 3, 2);
  assert.equal(mergeIntegrity(4, 1) & 3, 1);
  assert.equal(mergeIntegrity(0, 2), 2);
});

test('the short id is the one the game prints', () => {
  assert.equal(shortId(''), '811c9dc5');
  assert.equal(shortId('a'), 'e40c292c');
  assert.equal(shortId(ID).length, 8);
});

test('a character reported unknown, then verified, takes its stored mission into the statistics and a league', () => {
  const env = makeLobby();
  const c = signIn(env);
  assert.match(login(c, -1).note, /unknown .*saved but not counted/);
  const first = mission(c);
  assert.match(first.note, /saved but not counted/);
  assert.deepEqual(stats(c), []);
  assert.equal(league(c).current, undefined, 'no league membership while unknown');
  const again = login(c, 0);
  assert.match(again.note, /became verified.*league membership created in tier 0 for its stored mission/);
  assert.equal(stats(c).length, 1);
  assert.equal(stats(c)[0].country, 'br');
  assert.equal(stats(c)[0].score_low_bits, 400);
  const view = league(c).current;
  assert.equal(view.tier_index, 0);
  assert.equal([...view.members_promote, ...view.members_remain, ...view.members_demote].length, 1);
  assert.equal([...view.members_promote, ...view.members_remain, ...view.members_demote][0].score, 400, 'the stored mission is its XP');
  login(c, 0);
  assert.equal(stats(c)[0].score_low_bits, 400, 'a further login adds nothing twice');
  const resend = mission(c);
  assert.equal(resend.status, 'ok');
  assert.equal(stats(c)[0].score_low_bits, 800, 'a new run adds, the stored one stays one run');
});

test('a resent mission is not duplicated and a modified character never counts after reconnecting', () => {
  const env = makeLobby();
  const c = signIn(env);
  login(c, 0);
  const run = runId();
  const send = () => c.call('unx.request', { req: 'submitMissionEndStats', data: { score: 300, aliens_killed: 2 }, run });
  assert.match(send().note, /counted: league round -?\d+, country br; league membership created in tier 0/);
  assert.match(send().note, /already counted/);
  assert.equal(stats(c)[0].score_low_bits, 300);
  login(c, 1);
  assert.deepEqual(stats(c), [], 'a modified mark takes its runs out of the statistics');
  assert.match(login(c, 0).note, /marked modified/);
  assert.deepEqual(stats(c), []);
  assert.match(mission(c).note, /marked as modified/);
});

test('characters of one account keep independent states and accounts are isolated', () => {
  const env = makeLobby();
  const c = signIn(env);
  const other = '5-2026-12-02T20:00:00.00Z-Player';
  login(c, 0);
  assert.match(login(c, -1, other).note, /unknown/);
  assert.match(mission(c).note, /saved but not counted/, 'the selected character is the unknown one');
  login(c, 0);
  assert.match(mission(c).note, /counted: league round/);
  const b = env.connect('198.51.100.10');
  b.hello({ name: 'Bravo' });
  assert.match(login(b, -1).note, /unknown/, 'another account is not touched by it');
});
