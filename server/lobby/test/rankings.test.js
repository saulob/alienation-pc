import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import { recordEncounter } from '../src/encounters.js';
import { COUNTERS, DEFAULT_POLICY, SCORE_LIMITS, eligible, integrityState, resolvePolicy, zoneSizes, zonesOf } from '../src/rankings.js';

const DAY = 24 * 3600 * 1000;
let players = 0;
let runs = 0;

const runId = () => (++runs).toString(16).padStart(32, '0');
const character = (n) => `${1000 + n}-2026-11-20T06:21:32.94Z-P${n}`;

// A signed-in player with a UNX login. `integrity` is what the game port reports: 0 verified, -1 unknown, 1 or 2 modified.
function player(env, { country = 'br', integrity = 0, statistics = true, name, id } = {}) {
  players += 1;
  const c = env.connect(`198.51.100.${(players % 200) + 1}`);
  assert.equal(c.hello({ name: name ?? `Player${players}` }).code, 'ok');
  const login = c.call('unx.request', { req: 'login', data: { character: { id: id ?? character(players), armor: 'health_regen', level: 20,
    paragon_level: 0, game_mode: 'normal' } }, client: { country, statistics, integrity }, build: 'CUSA00062-1.06' });
  assert.equal(login.status, 'ok');
  return { c, id: login.result.id, account: c.account, character: id ?? character(players) };
}

const ask = (p, req, data, extra = {}) => p.c.call('unx.request', { req, data, ...extra });
const mission = (p, score, kills = 10, run = runId()) => ask(p, 'submitMissionEndStats', { score, aliens_killed: kills }, { run });
const league = (p) => ask(p, 'getCurrentLeagueGroupData').result;
const BR = 0x7262; // 'b' | 'r' << 8, the 16-bit region the game builds
const name = (env, p) => env.host.sql.get('SELECT name FROM accounts WHERE account = ?', p.account).name;
const members = (view) => [...view.members_promote, ...view.members_remain, ...view.members_demote];
const setCountry = (p, country) => p.c.call('profile.set', { country });
const relogin = (p, integrity, country = 'br') => p.c.call('unx.request', { req: 'login', data: { character: { id: p.character,
  armor: 'health_regen', level: 20 } }, client: { country, statistics: true, integrity }, build: 'CUSA00062-1.06' });

function record(p, board, score, info = '') { return p.c.call('unx.request', { req: 'score.record', board, score, info }); }
function board(p, b, friends = false) { return p.c.call('unx.request', { req: 'score.board', board: b, friends }); }
const counts = (r) => ({ entry_count: r.result.entry_count, own_index: r.result.own_index });
function range(p, b, start, count, friends = false) { return p.c.call('unx.request', { req: 'score.range', board: b, start, count, friends }); }

test('a player who never took part sees no current league and no history', () => {
  const env = makeLobby();
  const r = ask(player(env), 'getCurrentLeagueGroupData');
  assert.equal(r.status, 'ok');
  assert.equal(r.result.current, undefined);
  assert.deepEqual(r.result.concluded, []);
});

test('a finished mission joins the running round and counts its XP', () => {
  const env = makeLobby();
  const p = player(env);
  const r = mission(p, 1200, 14);
  assert.equal(r.status, 'ok');
  assert.equal(new Date(r.result.current.end_time) - new Date(r.result.current.starts_at), 7 * DAY);
  assert.equal(r.result.current.tier_index, 0);
  assert.deepEqual(members(r.result.current), [{ id: p.id, user_id: name(env, p), country: BR, score: 1200 }]);
  mission(p, 300, 2);
  assert.equal(league(p).current.members_remain[0].score, 1500);
});

test('a league group holds at most ten real players and never invents competitors', () => {
  const env = makeLobby();
  const ps = Array.from({ length: 11 }, () => player(env));
  const seen = ps.map((p) => mission(p, 100).result.current.id);
  assert.equal(new Set(seen.slice(0, 10)).size, 1);
  assert.notEqual(seen[10], seen[0]);
  assert.deepEqual(new Set(members(league(ps[0]).current).map((m) => m.id)), new Set(ps.slice(0, 10).map((p) => p.id)));
  assert.equal(members(league(ps[10]).current).length, 1);
});

test('zones: shares, edges, ties and zero XP', () => {
  assert.deepEqual(zoneSizes(10, 2), { promote: 3, demote: 3 });
  assert.deepEqual(zoneSizes(10, 0), { promote: 3, demote: 0 });
  assert.deepEqual(zoneSizes(10, DEFAULT_POLICY.tiers - 1), { promote: 0, demote: 3 });
  assert.deepEqual(zoneSizes(3, 2), { promote: 0, demote: 0 });
  const rows = (...scores) => scores.map((score, i) => ({ account: `a${i}`, score }));
  const alone = zonesOf(rows(500), 0);
  assert.deepEqual([alone.promote.length, alone.demote.length, alone.remain.length], [0, 0, 1]);
  const tied = zonesOf(rows(900, 800, 700, 700, 600, 500, 400, 300, 200, 100), 1);
  assert.deepEqual(tied.promote.map((r) => r.account), ['a0', 'a1'], 'players tied across the promotion edge stay');
  const zero = zonesOf(rows(100, 0, 0, 0, 0, 0, 0, 0, 0, 0), 0);
  assert.deepEqual(zero.promote.map((r) => r.account), ['a0']);
  const noXp = zonesOf(rows(0, 0, 0, 0, 0, 0, 0, 0, 0, 0), 0);
  assert.equal(noXp.promote.length, 0);
  const bottom = zonesOf(rows(900, 800, 700, 600, 500, 400, 200, 200, 200, 100), 1);
  assert.deepEqual(bottom.demote.map((r) => r.account), ['a9'], 'players tied across the relegation edge stay');
});

test('the round ends on the server clock and the next round starts in the new tier', () => {
  const env = makeLobby();
  const ps = Array.from({ length: 10 }, () => player(env));
  ps.forEach((p, i) => mission(p, (i + 1) * 100));
  env.advance(8 * DAY);
  const done = league(ps[9]);
  assert.equal(done.current, undefined, 'a round the player has not played yet is not joined by looking');
  assert.equal(done.concluded.length, 1);
  assert.deepEqual(done.concluded[0].members_promote.map((m) => m.id), [ps[9].id, ps[8].id, ps[7].id]);
  assert.deepEqual(done.concluded[0].members_demote, [], 'the lowest tier has no relegation');
  assert.deepEqual(league(ps[9]), done, 'reading a finished round twice changes nothing');
  assert.equal(mission(ps[9], 50).result.current.tier_index, 1);
  assert.equal(mission(ps[0], 50).result.current.tier_index, 0);
  assert.equal(mission(ps[5], 50).result.current.tier_index, 0);
});

test('a player alone in a group is never promoted, and a player who sat a round out keeps their tier', () => {
  const env = makeLobby();
  const solo = player(env);
  mission(solo, 5000);
  env.advance(8 * DAY);
  assert.equal(mission(solo, 10).result.current.tier_index, 0);
});

test('a promotion survives rounds the player sits out', () => {
  const env = makeLobby();
  const ps = Array.from({ length: 10 }, () => player(env));
  ps.forEach((p, i) => mission(p, (i + 1) * 100));
  env.advance(16 * DAY);
  assert.equal(mission(ps[9], 10).result.current.tier_index, 1);
  assert.equal(mission(ps[0], 10).result.current.tier_index, 0);
});

test('the league rules are configurable and out-of-range values are ignored', () => {
  assert.equal(resolvePolicy({ tiers: 5, groupSize: 4, zoneShare: 0.5 }).tiers, 5);
  assert.equal(resolvePolicy({ tiers: 999 }).tiers, DEFAULT_POLICY.tiers);
  assert.equal(resolvePolicy({ zoneShare: 'a lot' }).zoneShare, DEFAULT_POLICY.zoneShare);
  assert.equal(resolvePolicy('x').groupSize, 10);
  const env = makeLobby({ rankingPolicy: resolvePolicy({ groupSize: 2 }) });
  const ps = Array.from({ length: 3 }, () => player(env));
  const ids = ps.map((p) => mission(p, 100).result.current.id);
  assert.deepEqual([ids[0] === ids[1], ids[1] === ids[2]], [true, false]);
});

test('every finished mission has its own identity: resends count once, identical statistics from two missions count twice', () => {
  const env = makeLobby();
  const p = player(env);
  const first = runId();
  mission(p, 500, 10, first);
  mission(p, 500, 10, first);
  mission(p, 500, 10, first);
  assert.equal(league(p).current.members_remain[0].score, 500);
  mission(p, 500, 10);
  assert.equal(league(p).current.members_remain[0].score, 1000, 'the same statistics from another mission are another mission');
  const counters = env.lobby.unx.rankings.summary().counters;
  assert.equal(counters.stats_accepted.today, 2);
  assert.equal(counters.stats_duplicate.today, 2);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 2);
  assert.throws(() => env.host.sql.run(`INSERT INTO unx_runs (account, run, character, country, score, kills, round, at)
    VALUES (?, ?, 'c', 'br', 1, 1, 1, 1)`, p.account, first), /UNIQUE|constraint/i);
  const other = player(env);
  mission(other, 70, 1, first);
  assert.equal(members(league(other).current).find((m) => m.id === other.id).score, 70, 'run ids are per player');
});

test('a mission without a valid identity or with invalid numbers is refused', () => {
  const env = makeLobby();
  const p = player(env);
  const good = { score: 5, aliens_killed: 1 };
  for (const [data, run] of [[good, undefined], [good, 'abc'], [good, 'G'.repeat(32)], [{ score: -1, aliens_killed: 1 }, runId()],
    [{ score: 1.5, aliens_killed: 1 }, runId()], [{ score: 2_147_483_648 }, runId()], [{ score: 5, aliens_killed: 2_147_483_648 }, runId()],
    [{ score: 'x' }, runId()]]) {
    assert.equal(ask(p, 'submitMissionEndStats', data, { run }).status, 'bad_req', JSON.stringify([data, run]));
  }
  const stranger = env.connect('198.51.100.250');
  stranger.hello({ name: 'NoLogin' });
  assert.equal(ask({ c: stranger }, 'submitMissionEndStats', good, { run: runId() }).status, 'bad_req');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 0);
  assert.ok(env.lobby.unx.rankings.summary().counters.stats_rejected.today >= 8);
});

test('a submission that fails midway leaves nothing behind and can be sent again', () => {
  const env = makeLobby();
  const p = player(env);
  const rankings = env.lobby.unx.rankings;
  const run = runId();
  const original = rankings.sql.run;
  rankings.sql.run = (query, ...args) => {
    if (/INSERT INTO unx_league_members/.test(query)) throw new Error('disk full');
    return original(query, ...args);
  };
  assert.throws(() => mission(p, 900, 9, run), /disk full/);
  rankings.sql.run = original;
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 0);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_league_groups').n, 0);
  assert.equal(mission(p, 900, 9, run).status, 'ok');
  assert.equal(league(p).current.members_remain[0].score, 900);
});

test('integrity states: verified, unknown and modified stay distinct', () => {
  assert.equal(integrityState(0), 'verified');
  assert.equal(integrityState(4), 'unknown');
  assert.equal(integrityState(null), 'unknown');
  assert.equal(integrityState(1), 'modified');
  assert.equal(integrityState(5), 'modified');
  assert.equal(eligible(4), true);
  assert.equal(eligible(2), false);
});

test('unknown characters are stored apart: they never enter a verified ranking unless the policy says so', () => {
  const env = makeLobby();
  const unknown = player(env, { integrity: -1, name: 'Legacy' });
  const verified = player(env, { name: 'Clean' });
  mission(unknown, 9000, 90);
  mission(verified, 100, 1);
  assert.equal(league(unknown).current, undefined);
  assert.equal(league(unknown).concluded.length, 0);
  assert.deepEqual(members(league(verified).current), [{ id: verified.id, user_id: name(env, verified), country: BR, score: 100 }]);
  assert.equal(ask(verified, 'countryStatsReport').result.current_stats.stats[0].score_low_bits, 100);
  record(unknown, 0, 777);
  record(verified, 0, 5);
  assert.deepEqual(range(verified, 0, 0, 10).result.entries.map((e) => e.name), ['Clean']);
  const summary = env.lobby.unx.rankings.summary();
  assert.equal(summary.stored_runs, 2);
  assert.equal(summary.counted_runs, 1);
  assert.equal(summary.counters.stats_unverified.today, 1);
  assert.equal(summary.counters.score_unverified.today, 1);
  assert.equal(summary.unverified_saves, 1);
  const open = makeLobby({ rankingPolicy: resolvePolicy({ includeUnverified: true }) });
  const legacy = player(open, { integrity: -1, name: 'Legacy' });
  mission(legacy, 40);
  assert.deepEqual(members(league(legacy).current), [{ id: legacy.id, user_id: name(open, legacy), country: BR, score: 40 }]);
  const cheat = player(open, { integrity: 1 });
  mission(cheat, 99999);
  assert.equal(league(cheat).current, undefined, 'a modified character never counts, whatever the policy');
});

test('a character marked modified later disappears from every aggregate, including past rounds', () => {
  const env = makeLobby();
  const a = player(env, { name: 'Ann' });
  const b = player(env, { name: 'Bob', country: 'jp' });
  mission(a, 2000, 20);
  mission(b, 500, 5);
  record(a, 0, 300);
  assert.deepEqual(ask(a, 'countryStatsReport').result.current_stats.stats.map((s) => s.country), ['br', 'jp']);
  env.advance(8 * DAY);
  relogin(a, 2);
  assert.deepEqual(ask(b, 'countryStatsReport').result.current_stats.stats.map((s) => s.country), ['jp']);
  const scores = Object.fromEntries(members(league(b).concluded[0]).map((m) => [m.id, m.score]));
  assert.equal(scores[a.id], 0, 'the modified player keeps a seat but no XP');
  assert.equal(scores[b.id], 500);
  assert.equal(range(b, 0, 0, 10).result.entries.length, 0);
  assert.equal(mission(a, 10).result.current, undefined, 'and a modified character contributes nothing new');
});

test('mission statistics respect the statistics privacy setting and a changed country does not move old missions', () => {
  const env = makeLobby();
  const hidden = player(env, { statistics: false, name: 'Private' });
  mission(hidden, 800);
  assert.equal(league(hidden).current, undefined);
  assert.equal(env.lobby.unx.rankings.summary().counters.stats_private.today, 1);
  const p = player(env, { country: 'br' });
  mission(p, 100, 1);
  setCountry(p, 'jp');
  mission(p, 50, 1);
  const by = Object.fromEntries(ask(p, 'countryStatsReport').result.current_stats.stats.map((s) => [s.country, s.score_low_bits]));
  assert.deepEqual(by, { br: 100, jp: 50 });
  const none = player(env, { country: '' });
  mission(none, 999, 9);
  assert.equal(ask(none, 'countryStatsReport').result.current_stats.stats.length, 2, 'no country: the league only');
  assert.equal(members(league(none).current)[0].score, 999);
});

test('the country report totals persisted runs, splits 64-bit values and keeps a snapshot for the change', () => {
  const env = makeLobby();
  assert.deepEqual(ask(player(env, { country: '' }), 'countryStatsReport').result.current_stats.stats, []);
  const a = player(env, { country: 'br' });
  const b = player(env, { country: 'br' });
  const c = player(env, { country: 'jp' });
  mission(a, 3_000_000, 500);
  mission(b, 1_000_000, 100);
  mission(c, 500, 5);
  const report = ask(c, 'countryStatsReport').result;
  assert.match(report.current_stats.created_at, /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/);
  const by = Object.fromEntries(report.current_stats.stats.map((s) => [s.country, s]));
  assert.equal(by.br.score_low_bits, 2_000_000, 'the AVERAGE XP column is the average per player, not the total');
  assert.equal(by.br.score_ratio, 2_000_000);
  assert.equal(by.br.total_aliens_killed_low_bits, 600);
  assert.equal(report.previous_stats, undefined);
  env.advance(11 * 60 * 1000);
  mission(c, 700, 7);
  const later = ask(c, 'countryStatsReport').result;
  assert.equal(later.previous_stats.stats.find((s) => s.country === 'jp').score_low_bits, 500);
  assert.equal(later.current_stats.stats.find((s) => s.country === 'jp').score_low_bits, 1200);
  const big = env.lobby.unx.rankings.constructor.stat({ country: 'zz', score: 2 ** 33 + 5, kills: 2 ** 32, players: 1 });
  assert.deepEqual([big.score_high_bits, big.score_low_bits, big.total_aliens_killed_high_bits, big.total_aliens_killed_low_bits], [2, 5, 1, 0]);
});

test('the average XP is per counted player, rounded down for the column and exact for the ranking', () => {
  const env = makeLobby();
  const a = player(env, { country: 'pt' });
  const b = player(env, { country: 'pt' });
  mission(a, 5);
  mission(b, 6);
  const pt = ask(a, 'countryStatsReport').result.current_stats.stats.find((x) => x.country === 'pt');
  assert.deepEqual([pt.score_low_bits, pt.score_ratio, pt.total_aliens_killed_low_bits], [5, 5.5, 20]);
});

test('a chosen country is known before any mission: a login seeds it once, only the profile changes or clears it', () => {
  const env = makeLobby();
  const p = player(env, { country: 'br', integrity: -1 });
  const stored = () => env.host.sql.get('SELECT country FROM unx_players WHERE account = ?', p.account).country;
  assert.equal(stored(), 'br');
  assert.deepEqual(ask(p, 'countryStatsReport').result.current_stats.stats, [], 'no entry is invented for it');
  relogin(p, -1, '');
  assert.equal(stored(), 'br', 'a login without a country never clears it');
  relogin(p, -1, 'JP');
  assert.equal(stored(), 'br', 'a login never changes it');
  assert.equal(setCountry(p, 'JP').code, 'bad_request');
  assert.equal(setCountry(p, 'jp').country, 'jp');
  assert.equal(stored(), 'jp');
  relogin(p, -1, 'br');
  assert.equal(stored(), 'jp');
  assert.equal(setCountry(p, '').country, '');
  relogin(p, -1, 'br');
  assert.equal(stored(), '', 'after an explicit clear a login does not choose again');
});

test('subscribing is accepted', () => {
  const env = makeLobby();
  const p = player(env, { country: '' });
  assert.equal(ask(p, 'subscribeToCountryStatsReports').status, 'ok');
  assert.equal(ask(p, 'unsubscribeFromCountryStatsReports').status, 'ok');
});

test('score boards keep each player\'s best, rank deterministically and share ranks on ties', () => {
  const env = makeLobby();
  const a = player(env, { name: 'Ann' });
  const b = player(env, { name: 'Bob' });
  const c = player(env, { name: 'Cid' });
  assert.equal(record(a, 0, 500, 'AAAA').result.recorded, true);
  env.advance(1000);
  assert.equal(record(b, 0, 900, 'BBBB').result.recorded, true);
  env.advance(1000);
  assert.equal(record(c, 0, 900, 'CCCC').result.recorded, true);
  assert.equal(record(a, 0, 400, 'AAAA').result.recorded, false);
  assert.equal(record(a, 0, 500, 'AAAA').result.recorded, false);
  const page = range(a, 0, 0, 10).result.entries;
  assert.deepEqual(page.map((e) => [e.name, e.score, e.rank, e.index]), [['Bob', 900, 1, 0], ['Cid', 900, 1, 1], ['Ann', 500, 3, 2]]);
  assert.equal(page[0].info, 'BBBB');
  assert.equal(range(a, 0, 0, 10).result.total, 3);
  const mine = board(a, 0).result.own;
  assert.deepEqual([mine.name, mine.score, mine.rank, mine.info], ['Ann', 500, 3, 'AAAA']);
  assert.equal(board(player(env), 0).result.own, undefined);
  assert.match(page[0].date, /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$/);
  assert.deepEqual(counts(board(a, 0)), { entry_count: 3, own_index: 2 });
  assert.deepEqual(counts(board(a, 1)), { entry_count: 0, own_index: -1 });
  assert.equal(range(a, 0, 1, 1).result.entries[0].name, 'Cid');
  assert.equal(record(a, 0, 700, 'AAAA').result.rank, 3);
  assert.equal(record(a, 0, 950, 'AAAA').result.rank, 1);
});

test('normal, hardcore and invasion boards are separate and invalid input is refused', () => {
  const env = makeLobby();
  const a = player(env);
  recordEncounter(env.host.sql, env.host.now(), 'defender', [a.account]);
  record(a, 2, 111);
  record(a, 8, 222);
  record(a, 13, 333);
  assert.equal(range(a, 2, 0, 5).result.entries[0].score, 111);
  assert.equal(range(a, 8, 0, 5).result.entries[0].score, 222);
  assert.equal(range(a, 12, 0, 5).result.entries.length, 0);
  assert.equal(range(a, 13, 0, 5).result.entries[0].score, 333);
  for (const bad of [{ board: -1, score: 1 }, { board: SCORE_LIMITS.boards, score: 1 }, { board: 1.5, score: 1 }, { board: 1, score: -1 },
    { board: 1, score: 2 ** 60 }, { board: 1, score: 1, info: '!!' }, { board: 1, score: 1, info: 'A'.repeat(300) }]) {
    assert.equal(a.c.call('unx.request', { req: 'score.record', ...bad }).status, 'bad_req', JSON.stringify(bad));
  }
  assert.equal(range(a, 1, 0, 0).status, 'bad_req');
  assert.equal(range(a, 1, 0, SCORE_LIMITS.page + 1).status, 'bad_req');
  assert.equal(board(a, 99).status, 'bad_req');
  const stranger = env.connect('198.51.100.251');
  stranger.hello({ name: 'NoLogin' });
  assert.equal(stranger.call('unx.request', { req: 'score.record', board: 0, score: 5 }).status, 'bad_req');
});

test('friends only lists the player and their friends; a player who keeps statistics private is not on any board', () => {
  const env = makeLobby();
  const a = player(env, { name: 'Ann' });
  const b = player(env, { name: 'Bob' });
  const c = player(env, { name: 'Cid', statistics: false });
  env.lobby.makeFriends(a.account, b.account);
  record(a, 3, 100);
  record(b, 3, 300);
  assert.deepEqual(record(c, 3, 200).result, { recorded: false, private: true });
  assert.deepEqual(range(a, 3, 0, 10, true).result.entries.map((e) => e.name), ['Bob', 'Ann']);
  assert.deepEqual(counts(board(a, 3, true)), { entry_count: 2, own_index: 1 });
  assert.deepEqual(range(c, 3, 0, 10).result.entries.map((e) => e.name), ['Bob', 'Ann']);
});

test('a modified character never appears, and a mark added later removes its entries', () => {
  const env = makeLobby();
  const a = player(env, { name: 'Ann' });
  const cheat = player(env, { name: 'Cheat', integrity: 1 });
  assert.deepEqual(record(cheat, 0, 9999).result, { recorded: false, excluded: true });
  record(a, 0, 10);
  const later = player(env, { name: 'Later' });
  record(later, 0, 5000);
  assert.equal(range(a, 0, 0, 10).result.entries.length, 2);
  relogin(later, 2);
  assert.deepEqual(range(a, 0, 0, 10).result.entries.map((e) => e.name), ['Ann']);
  assert.deepEqual(counts(board(a, 0)), { entry_count: 1, own_index: 0 });
});

test('ranking requests are limited per account without closing the lobby socket', () => {
  const env = makeLobby();
  const a = player(env);
  let limited = 0;
  for (let i = 0; i < 45; i += 1) {
    const r = board(a, 0);
    if (r.limited || r.code === 'limit') limited += 1;
  }
  assert.ok(limited > 0);
  assert.equal(a.c.closedWith, null);
});

test('the administration summary separates counted, unverified, modified, duplicate and rejected without naming anyone', () => {
  const env = makeLobby();
  const a = player(env, { name: 'Secret Name', country: 'de' });
  const legacy = player(env, { integrity: -1 });
  const cheat = player(env, { integrity: 2 });
  const run = runId();
  mission(a, 4000, 40, run);
  mission(a, 4000, 40, run);
  mission(legacy, 1);
  mission(cheat, 1);
  ask(a, 'submitMissionEndStats', { score: -1 }, { run: runId() });
  recordEncounter(env.host.sql, env.host.now(), 'invader', [a.account]);
  record(a, 1, 10);
  record(a, 7, 20);
  record(a, 12, 30);
  const s = env.lobby.metricsSummary().rankings;
  assert.equal(s.players, 3);
  assert.equal(s.countries, 2);
  assert.equal(s.country_entries, 1);
  assert.deepEqual([s.ark_ship_normal, s.ark_ship_hardcore, s.invasion], [1, 1, 1]);
  assert.equal(s.counted_runs, 1);
  assert.equal(s.stored_runs, 2);
  assert.equal(s.league.participants, 1);
  assert.equal(s.league.groups_by_tier.length, DEFAULT_POLICY.tiers);
  assert.equal(s.league.groups_by_tier[0], 1);
  assert.deepEqual(Object.keys(s.counters).sort(), [...COUNTERS].sort());
  const c = Object.fromEntries(Object.entries(s.counters).map(([k, v]) => [k, v.today]));
  assert.deepEqual([c.stats_accepted, c.stats_unverified, c.stats_excluded, c.stats_duplicate, c.stats_rejected], [1, 1, 1, 1, 1]);
  assert.equal(c.login_ok, 3);
  assert.equal(c.score_recorded, 3);
  assert.equal(s.excluded_saves, 1);
  assert.equal(s.unverified_saves, 1);
  const text = JSON.stringify(s);
  assert.equal(text.includes('Secret Name'), false);
  assert.equal(text.includes(a.account), false);
});

test('unknown and unserved requests are still refused', () => {
  const env = makeLobby();
  const a = player(env);
  for (const req of ['getServerInfo', 'getGlobalMissions', 'startGlobalMission', 'createOnlineMission', 'score.nothing']) {
    assert.equal(ask(a, req).status, 'bad_req', req);
  }
});

test('a lone verified player enrolls with the first mission, stays in the first tier, and the log note says why', () => {
  const env = makeLobby();
  const p = player(env, { country: 'br' });
  assert.equal(league(p).current, undefined, 'no league before a mission');
  const first = mission(p, 800, 12);
  assert.match(first.note, /^counted: league round -?\d+, country br; league membership created in tier 0$/);
  assert.equal(first.result.current.tier_index, 0);
  assert.deepEqual(members(first.result.current), [{ id: p.id, user_id: name(env, p), country: BR, score: 800 }]);
  assert.equal(first.result.current.members_promote.length, 0, 'alone: nobody is promoted');
  assert.equal(mission(p, 1, 1, '0'.repeat(32)).status, 'ok');
  assert.equal(mission(p, 1, 1, '0'.repeat(32)).note, 'already counted (a resend)');
  const stats = ask(p, 'countryStatsReport').result.current_stats.stats;
  assert.deepEqual(stats.map((s) => [s.country, s.score_low_bits]), [['br', 801]], 'the XP of 800 and 1, the resend of the second not counted again');
});

test('every refusal of a mission names its reason and invents no membership', () => {
  const env = makeLobby();
  const unknown = player(env, { integrity: -1 });
  assert.match(mission(unknown, 100).note, /^saved but not counted: the character is not verified/);
  assert.equal(league(unknown).current, undefined);
  const modified = player(env, { integrity: 1 });
  assert.equal(mission(modified, 100).note, 'not counted: the character is marked as modified');
  const hidden = player(env, { statistics: false });
  assert.equal(mission(hidden, 100).note, 'not counted: statistics are not shared');
  const bad = player(env);
  assert.equal(ask(bad, 'submitMissionEndStats', { score: -1 }, { run: runId() }).note, 'not counted: score -1 is outside 0..2147483647');
  const none = player(env, { country: '' });
  assert.match(mission(none, 100).note, /no country chosen/);
});

test('a league member row carries what the original row renderer reads: the name, the 16-bit country and the XP', () => {
  const env = makeLobby();
  const p = player(env, { country: 'br', name: 'Solo' });
  mission(p, 2314);
  const row = league(p).current.members_remain[0];
  assert.deepEqual(Object.keys(row).sort(), ['country', 'id', 'score', 'user_id']);
  assert.equal(row.user_id, 'Solo');
  assert.equal(String.fromCharCode(row.country & 255, row.country >> 8), 'br');
  assert.equal(row.score, 2314);
  assert.equal(league(p).current.members_promote.length + league(p).current.members_demote.length, 0, 'a lone player stays');
  setCountry(p, '');
  assert.equal(league(p).current.members_remain[0].country, 0, 'no country is the unknown flag, not a guessed one');
});

const me = (p) => {
  const { re, code, ...body } = p.c.call('rankings.me');
  assert.equal(code, 'ok');
  return body;
};

test('rankings.me tells the launcher the account\'s own eligibility without naming the character or writing anything', () => {
  const env = makeLobby();
  const rows = () => env.host.sql.get('SELECT (SELECT COUNT(*) FROM unx_players) AS p, (SELECT COUNT(*) FROM unx_characters) AS c, (SELECT COUNT(*) FROM unx_scores) AS s, (SELECT COUNT(*) FROM unx_runs) AS r').p;
  const stranger = env.connect('198.51.100.90');
  stranger.hello({ name: 'Stranger' });
  assert.deepEqual(me({ c: stranger }), { known: false, participating: false, counted: false, integrity: 'none' });
  assert.equal(rows(), 0, 'asking registers nobody');

  const verified = player(env, { country: 'br' });
  assert.deepEqual(me(verified), { known: true, participating: true, counted: true, integrity: 'verified', country: 'br', player_id: verified.id });
  const unknown = player(env, { integrity: -1 });
  assert.equal(me(unknown).integrity, 'unknown');
  assert.equal(me(unknown).counted, false);
  const modified = player(env, { integrity: 1 });
  assert.equal(me(modified).integrity, 'modified');
  assert.equal(me(modified).counted, false);
  const quiet = player(env, { statistics: false });
  const own = me(quiet);
  assert.equal(own.participating, false);
  assert.equal(own.counted, false);
  assert.equal(own.integrity, 'verified', 'keeping statistics private does not change the character\'s integrity');
  for (const p of [verified, unknown, modified, quiet]) {
    assert.deepEqual(Object.keys(me(p)).sort(), ['counted', 'country', 'integrity', 'known', 'participating', 'player_id']);
  }
});

test('rankings.me follows the integrity the rankings use: a modified character is out of every board at once', () => {
  const env = makeLobby();
  const p = player(env);
  assert.equal(record(p, 0, 50).result.recorded, true);
  assert.equal(board(p, 0).result.entry_count, 1);
  assert.equal(me(p).counted, true);
  assert.equal(relogin(p, 1).status, 'ok');
  assert.equal(me(p).counted, false);
  assert.equal(board(p, 0).result.entry_count, 0);
});
