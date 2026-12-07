import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import { INTEGRITY, UNX_CAPABILITY, UNX_REQUESTS, competitive, integrityOf } from '../src/unx.js';
import { PROTECTION } from '../src/abuse.js';

const CHARACTER = '224630861-2026-11-20T06:21:32.94Z-Player';
const login = (id = CHARACTER, extra = {}) => ({ req: 'login', data: { character: { id, armor: 'health_regen', level: 12,
  paragon_level: 3, game_mode: 'normal', ...extra.data }, ...extra.top }, client: { country: 'br', statistics: true, integrity: 0, ...extra.client }, build: 'CUSA00062-1.06' });

function signedIn(env, name) {
  const c = env.connect(`198.51.100.${Math.floor(Math.random() * 200) + 1}`);
  const hello = c.hello({ name });
  assert.equal(hello.code, 'ok');
  return { c, hello };
}

test('hello offers the unx service with its requests', () => {
  const env = makeLobby();
  const { hello } = signedIn(env, 'Alpha');
  assert.deepEqual(hello.capabilities.unx, UNX_CAPABILITY);
  assert.equal(hello.capabilities.unx.version, 2);
  assert.ok(hello.capabilities.unx.requests.includes('login'));
  assert.equal(hello.capabilities.relay_supported, true); // the relay capability is untouched
});

test('login registers a player once and keeps the same id', () => {
  const env = makeLobby();
  const { c } = signedIn(env, 'Alpha');
  const first = c.call('unx.request', login());
  assert.equal(first.code, 'ok');
  assert.equal(first.status, 'ok');
  assert.ok(Number.isInteger(first.result.id) && first.result.id > 0);
  const again = c.call('unx.request', login());
  assert.equal(again.result.id, first.result.id);
  const other = signedIn(env, 'Bravo').c.call('unx.request', login('999-2026-11-20T06:21:32.94Z-Bravo'));
  assert.notEqual(other.result.id, first.result.id);
});

test('requests need a signed-in account and well-formed fields', () => {
  const env = makeLobby();
  const stranger = env.connect('198.51.100.9');
  assert.equal(stranger.call('unx.request', login()).code, 'no_session');
  const { c } = signedIn(env, 'Alpha');
  assert.equal(c.call('unx.request', { req: 5 }).code, 'bad_request');
  assert.equal(c.call('unx.request', { req: 'login', data: 'x' }).code, 'bad_request');
  for (const bad of [login(''), login('x'.repeat(97)), login('ab'), login(CHARACTER, { client: { integrity: 9 } }),
    { req: 'login', data: {}, client: {} }, { req: 'login', data: { character: 'x' }, client: {} }]) {
    const r = c.call('unx.request', bad);
    assert.equal(r.status, 'bad_req', JSON.stringify(bad));
  }
  // the game's own values are never refused for their shape: they are normalised
  const odd = c.call('unx.request', login(CHARACTER, { data: { armor: 'Health Regen', level: -1, paragon_level: 1.5, game_mode: 'Hard Core' } }));
  assert.equal(odd.status, 'ok');
  const stored = env.host.sql.get('SELECT * FROM unx_characters');
  assert.deepEqual([stored.armor, stored.level, stored.paragon, stored.mode], ['health_regen', 0, 1, 'hard_core']);
  const numeric = c.call('unx.request', login(CHARACTER, { data: { armor: 7, level: 5000 } }));
  assert.equal(numeric.status, 'ok');
  assert.equal(env.host.sql.get('SELECT level FROM unx_characters').level, 1000);
  const spaced = c.call('unx.request', login('224630861-2026-11-20T06:21:32.94Z-Some Player'));
  assert.equal(spaced.status, 'ok');
  const fresh = signedIn(env, 'Fresh').c;
  assert.equal(fresh.call('unx.request', { req: 'joinLeague', data: {} }).status, 'bad_req', 'a league needs a login first');
  assert.equal(c.call('unx.request', { req: 'getServerInfo' }).status, 'bad_req');
});

test('an account never reads or writes another account\'s characters', () => {
  const env = makeLobby();
  const a = signedIn(env, 'Alpha').c;
  const b = signedIn(env, 'Bravo').c;
  // the same character id on another account is another character
  const ids = [a.call('unx.request', login(CHARACTER)).result.id,
    b.call('unx.request', login(CHARACTER, { data: { level: 40 } })).result.id];
  assert.notEqual(ids[0], ids[1]);
  a.call('unx.request', { req: 'updateOwnPlayerData', data: { character: { level: 13, paragon_level: 4 } } });
  const seen = b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [ids[0], ids[1]] } });
  assert.equal(seen.status, 'ok');
  const alpha = seen.result.find((p) => p.id === String(ids[0]));
  const bravo = seen.result.find((p) => p.id === String(ids[1]));
  assert.equal(alpha.character.level, 13);
  assert.equal(alpha.character.paragon_level, 4);
  assert.equal(bravo.character.level, 40);
  assert.equal(alpha.user_id, 'Alpha');
});

test('another player\'s data is public information only', () => {
  const env = makeLobby();
  const a = signedIn(env, 'Alpha').c;
  const b = signedIn(env, 'Bravo').c;
  const id = a.call('unx.request', login(CHARACTER, { client: { country: 'DE' } })).result.id;
  const seen = b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [id] } }).result[0];
  assert.deepEqual(Object.keys(seen).sort(), ['character', 'country', 'id', 'user_id']);
  assert.deepEqual(Object.keys(seen.character).sort(), ['armor', 'level', 'paragon_level']);
  assert.equal(seen.country, 'de');
  for (const key of ['account', 'secret', 'integrity', 'character_id', 'friend_code']) assert.equal(key in seen, false);
  assert.equal(JSON.stringify(seen).includes(CHARACTER), false);
});

test('country is only what the client says, never derived from the connection', () => {
  const env = makeLobby();
  const a = env.connect('203.0.113.50', 'JP');
  assert.equal(a.hello({ name: 'Alpha' }).code, 'ok');
  const none = a.call('unx.request', login(CHARACTER, { client: { country: '' } })).result.id;
  const b = signedIn(env, 'Bravo').c;
  assert.equal(b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [none] } }).result[0].country, 'xx');
  const bad = a.call('unx.request', login(CHARACTER, { client: { country: 'japan' } })).result.id;
  assert.equal(b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [bad] } }).result[0].country, 'xx');
});

test('a player who keeps statistics private is neither listed nor counted', () => {
  const env = makeLobby();
  const a = signedIn(env, 'Alpha').c;
  const b = signedIn(env, 'Bravo').c;
  const hidden = a.call('unx.request', login(CHARACTER, { client: { statistics: false } })).result.id;
  b.call('unx.request', login('2-2026-11-20T06:21:32.94Z-Bravo'));
  assert.deepEqual(b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [hidden] } }).result, []);
  assert.deepEqual(b.call('unx.request', { req: 'getGlobalStats' }).result, { player_count: 1, countries: [] });
});

test('reads refuse malformed id lists and answer an empty list for unknown players', () => {
  const env = makeLobby();
  const { c } = signedIn(env, 'Alpha');
  assert.deepEqual(c.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [] } }).result, []);
  assert.deepEqual(c.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [123456] } }).result, []);
  for (const ids of ['1', [0], [-1], [1.5], Array.from({ length: 17 }, (_, i) => i + 1), [2 ** 40]]) {
    assert.equal(c.call('unx.request', { req: 'getOtherPlayerData', data: { ids } }).status, 'bad_req', JSON.stringify(ids));
  }
  for (const ids of [['0'], ['-1'], ['01'], ['1.5'], ['x'], [''], ['2147483648'], [null], [true]]) {
    assert.equal(c.call('unx.request', { req: 'getOtherPlayerData', data: { ids } }).status, 'bad_req', JSON.stringify(ids));
  }
});

test('player ids go out as strings and come back as strings or numbers', () => {
  const env = makeLobby();
  const a = signedIn(env, 'Alpha').c;
  const b = signedIn(env, 'Bravo').c;
  const id = a.call('unx.request', login(CHARACTER)).result.id;
  // A squad's members arrive as strings (online_missions.js), a league's as numbers: the game asks with either.
  for (const asked of [id, String(id)]) {
    const seen = b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [asked] } });
    assert.equal(seen.status, 'ok');
    assert.deepEqual(seen.result.map((p) => p.id), [String(id)]);
  }
  assert.equal(b.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [id, String(id)] } }).result.length, 1);
});

test('global statistics count only real players and fabricate no kills or countries', () => {
  const env = makeLobby();
  const { c } = signedIn(env, 'Alpha');
  assert.deepEqual(c.call('unx.request', { req: 'getGlobalStats' }).result, { player_count: 0, countries: [] });
  c.call('unx.request', login());
  assert.deepEqual(c.call('unx.request', { req: 'getGlobalStats' }).result, { player_count: 1, countries: [] });
  assert.equal('kill_count' in c.call('unx.request', { req: 'getGlobalStats' }).result, false);
});

test('character integrity: modified marks are only ever added, unknown is lifted by a clean report', () => {
  const env = makeLobby();
  const { c, hello } = signedIn(env, 'Alpha');
  const peek = (character) => env.lobby.unx.integrity(hello.account, character);
  assert.equal(peek(CHARACTER), INTEGRITY.unknown); // never seen
  c.call('unx.request', login(CHARACTER, { client: { integrity: 0 } }));
  assert.equal(peek(CHARACTER), 0);
  assert.equal(competitive(peek(CHARACTER)), true);
  c.call('unx.request', login(CHARACTER, { client: { integrity: INTEGRITY.cheat } }));
  assert.equal(peek(CHARACTER), INTEGRITY.cheat);
  c.call('unx.request', login(CHARACTER, { client: { integrity: 0 } })); // a later claim of clean removes nothing
  assert.equal(peek(CHARACTER), INTEGRITY.cheat);
  assert.equal(competitive(peek(CHARACTER)), false);
  // a legacy character: the client could not vouch for it
  const legacy = '77-2026-01-01T00:00:00.00Z-Player';
  c.call('unx.request', login(legacy, { client: { integrity: -1 } }));
  assert.equal(peek(legacy), INTEGRITY.unknown);
  c.call('unx.request', login(legacy, { client: { integrity: -1 } }));
  assert.equal(peek(legacy), INTEGRITY.unknown, 'another report of unknown stays unknown');
  assert.equal(competitive(peek(legacy)), false);
  c.call('unx.request', login(legacy, { client: { integrity: 0 } }));
  assert.equal(peek(legacy), 0, 'a clean report lifts unknown');
  c.call('unx.request', login(legacy, { client: { integrity: -1 } }));
  assert.equal(peek(legacy), 0, 'a PC that never saw it created does not make a verified character unknown');
  c.call('unx.request', login(legacy, { client: { integrity: 2 } }));
  assert.equal(peek(legacy), 2);
  c.call('unx.request', login(legacy, { client: { integrity: 0 } }));
  assert.equal(peek(legacy), 2, 'a modified character never becomes verified by reconnecting');
  assert.equal(integrityOf(undefined), INTEGRITY.unknown);
  assert.equal(integrityOf(8), null);
  // another account's character with the same id is not marked
  const other = signedIn(env, 'Bravo');
  other.c.call('unx.request', login(CHARACTER, { client: { integrity: 0 } }));
  assert.equal(env.lobby.unx.integrity(other.hello.account, CHARACTER), 0);
});

test('an account keeps at most 64 characters', () => {
  const env = makeLobby();
  const { c } = signedIn(env, 'Alpha');
  const send = (id) => {
    env.advance(3000); // the request budget is not what is tested here
    return c.call('unx.request', login(id)).status;
  };
  for (let i = 0; i < 64; i++) assert.equal(send(`c${i}`), 'ok');
  assert.equal(send('c64'), 'bad_req');
  assert.equal(send('c3'), 'ok');
});

test('the client\'s own clock and ids never reach the stored row', () => {
  const env = makeLobby();
  const { c, hello } = signedIn(env, 'Alpha');
  c.call('unx.request', login(CHARACTER, { data: { last_login: 1, account_id: '999', auth_code: 'secret-code', user_id: 'x' } }));
  const dump = JSON.stringify([env.host.sql.all('SELECT * FROM unx_players'), env.host.sql.all('SELECT * FROM unx_characters')]);
  assert.equal(dump.includes('secret-code'), false);
  assert.equal(dump.includes('"999"'), false);
  assert.equal(env.host.sql.get('SELECT first_login FROM unx_players').first_login, env.clock.now);
  assert.equal(hello.code, 'ok');
});

test('unx requests are limited per account without closing the lobby socket', () => {
  const env = makeLobby();
  const { c } = signedIn(env, 'Alpha');
  let limited = null;
  for (let i = 0; i < PROTECTION.unxAccount.burst + 5 && !limited; i++) {
    env.clock.now += 100;
    const r = c.call('unx.request', { req: 'getGlobalStats' });
    if (r.limited) limited = r;
  }
  assert.ok(limited, 'the burst ends');
  assert.equal(limited.code, 'ok');
  assert.equal(limited.status, 'bad_req');
  assert.ok(limited.retry_ms > 0);
  assert.equal(c.closedWith, null);
  assert.equal(c.call('friends.list').code, 'ok'); // multiplayer operations keep working
  env.advance(60 * 1000);
  assert.equal(c.call('unx.request', { req: 'getGlobalStats' }).limited, undefined);
});

test('rooms, friends and invitations are unaffected by unx traffic', () => {
  const env = makeLobby();
  const a = signedIn(env, 'Alpha').c;
  const b = signedIn(env, 'Bravo').c;
  a.call('unx.request', login());
  const room = a.call('room.create', { world: 1, slots: 4, flags: 0x86000000, ints: [[0x4c, 3]], bin_int: [], bin_ext: [] });
  assert.equal(room.code, 'ok');
  assert.equal(b.call('unx.request', login('5-x-Bravo')).status, 'ok');
});

test('every field name the worker sends the game is a name the game port knows', () => {
  const names = readFileSync(new URL('../../../src/unx/unx_names.inc', import.meta.url), 'utf8');
  const known = new Set([...names.matchAll(/UNX_NAME\((\w+),/g)].map((m) => m[1]));
  for (const key of ['id', 'user_id', 'country', 'character', 'armor', 'level', 'paragon_level', 'player_count', 'countries',
    'status', 'result', 'ip']) {
    assert.ok(known.has(key), key);
  }
  for (const key of ['current_stats', 'previous_stats', 'stats', 'created_at', 'slot', 'difficulty', 'difficulty_cap_max', 'expires_at', 'spec', 'command',
    'objective', 'weapon', 'location', 'amount', 'extra', 'score_high_bits', 'score_low_bits', 'score_ratio',
    'total_aliens_killed_high_bits', 'total_aliens_killed_low_bits', 'current', 'concluded', 'members_promote', 'members_remain',
    'members_demote', 'tier_index', 'end_time', 'starts_at', 'score', 'aliens_killed', 'league_group_id']) {
    assert.ok(known.has(key), key);
  }
  assert.deepEqual([...UNX_REQUESTS].sort(), ['countryStatsReport', 'getBounties', 'getCurrentLeagueGroupData', 'getGlobalStats', 'getOtherPlayerData',
    'joinLeague', 'login', 'score.board', 'score.range', 'score.record', 'submitMissionEndStats', 'subscribeToCountryStatsReports',
    'unsubscribeFromCountryStatsReports', 'updateOwnPlayerData']);
});
