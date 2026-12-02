import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';

const login = (country, id = '1-2026-11-20T06:21:32.94Z-Player') => ({ req: 'login', data: { character: { id, armor: 'x', level: 1 } },
  client: { country, statistics: true, integrity: 0 }, build: 'CUSA00062-1.06' });

test('the profile country is stored for the account and read without any local configuration', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.5');
  assert.deepEqual(c.hello({ name: 'Alpha' }).profile, { country: '', chosen: false });
  assert.equal(c.call('profile.set', { country: 'br' }).country, 'br');
  assert.equal(c.call('profile.get').country, 'br');
  assert.equal(c.call('profile.get').chosen, true);
  const again = env.connect('198.51.100.6');
  Object.assign(again, { account: c.account, secret: c.secret });
  assert.equal(again.hello({ name: 'Alpha' }).profile.country, 'br', 'the same account on a new connection');
});

test('an empty login never clears a stored country; only an explicit change or clear does', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.5');
  c.hello({ name: 'Alpha' });
  c.call('profile.set', { country: 'br' });
  assert.equal(c.call('unx.request', login('')).status, 'ok');
  assert.equal(c.call('profile.get').country, 'br');
  assert.equal(c.call('unx.request', login('jp')).status, 'ok');
  assert.equal(c.call('profile.get').country, 'br');
  assert.equal(c.call('profile.set', { country: 'jp' }).country, 'jp');
  assert.equal(c.call('profile.set', { country: '' }).country, '');
  assert.equal(c.call('unx.request', login('br')).status, 'ok');
  assert.equal(c.call('profile.get').country, '');
});

test('a login seeds the country of an account that never chose one', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.5');
  c.hello({ name: 'Alpha' });
  c.call('unx.request', login('br'));
  assert.equal(c.call('profile.get').country, 'br');
});

test('a country chosen before the first login survives it and invents no ranking entry', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.5');
  c.hello({ name: 'Alpha' });
  c.call('profile.set', { country: 'br' });
  assert.equal(c.call('unx.request', { req: 'getGlobalStats' }).result.player_count, 0, 'a profile alone is not a player');
  c.call('unx.request', login(''));
  assert.equal(c.call('profile.get').country, 'br');
  assert.deepEqual(c.call('unx.request', { req: 'countryStatsReport' }).result.current_stats.stats, []);
});

test('accounts are isolated and a malformed country is refused', () => {
  const env = makeLobby();
  const a = env.connect('198.51.100.5');
  a.hello({ name: 'Alpha' });
  a.call('profile.set', { country: 'br' });
  const b = env.connect('198.51.100.6');
  b.hello({ name: 'Bravo' });
  assert.equal(b.call('profile.get').country, '');
  for (const bad of ['BR', 'bra', 'b', 7, null, undefined, {}]) {
    assert.equal(a.call('profile.set', { country: bad }).code, 'bad_request', String(bad));
  }
  assert.equal(a.call('profile.get').country, 'br');
  assert.equal(env.connect('198.51.100.7').call('profile.get').code, 'no_session');
});
