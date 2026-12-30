// ALN-B2J5JN: a league row carries its whole XP past the 31 bits of the game's scripts, for the clients and databases of the
// Workers before this one too, and nothing of who wins changes.
//   node --no-warnings --test-reporter=spec test/bugreports07.test.js
import { execFileSync } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show, writeMutant } from './support/counter_proofs.js';
import { RELEASED, releasedWorker } from './support/released_worker.js';
import { ask, finish, league, members, player, runId, secondComputer, schemas, statements, submit } from './support/synthetic.js';

const WEEK = 7 * 24 * 3600 * 1000;
const MOST = 2_147_483_647;
const EXACT = Number.MAX_SAFE_INTEGER;
const REPORT = [4_973_592_691, 4_616_497_043, 4_332_612_883, MOST];
const TOTALS = [0, 1, 9, 10, 99, 100, 999, 1000, 999_999, 1_000_000, 9_999_999, 10_000_000, 10_000_001, 16_777_215, 16_777_216, 16_777_217, 999_999_999,
  1_000_000_000, MOST - 2, MOST - 1, MOST, MOST + 1, MOST + 2, 3_000_000_000, 4_000_000_000, 4_294_967_294, 4_294_967_295, 4_294_967_296, 4_294_967_297,
  4_326_665_701, 4_332_612_883, 4_616_497_043, 4_973_592_691, 5_000_000_000, 9_999_999_999, 10_000_000_000, 99_999_999_999, 100_000_000_000,
  999_999_999_999, 1_000_000_000_000, EXACT - 1, EXACT];
const fixture = openFixture('alienation-league-xp');

// Missions of the round that add `xp` to a player who has none.
function give(env, p, xp) {
  const round = env.lobby.unx.rankings.roundOf(env.clock.now);
  env.host.sql.run(`INSERT INTO unx_runs (account, run, character, country, score, kills, round, at) VALUES (?, ?, ?, 'br', ?, 1, ?, ?)`,
    p.c.account, runId(), p.character, xp, round, env.clock.now);
}
const joined = (env, options) => {
  const p = player(env, options);
  finish(p, 0);
  return p;
};
const rowOf = (p, view = league(p).current) => members(view).find((m) => m.id === p.id);
const whole = (row) => ('score_high_bits' in row ? row.score_high_bits * 2 ** 32 + row.score_low_bits : row.score);
const zones = (view) => ['members_promote', 'members_remain', 'members_demote'].map((zone) => view[zone].map(whole));

function everyTotalGoesOutWhole({ makeLobby }) {
  for (const xp of TOTALS) {
    const env = makeLobby();
    const p = joined(env);
    give(env, p, xp);
    const row = rowOf(p);
    const words = xp >= MOST ? { score_high_bits: Math.floor(xp / 2 ** 32), score_low_bits: xp % 2 ** 32 } : {};
    same(row, { id: p.id, user_id: row.user_id, country: row.country, score: Math.min(xp, MOST), ...words }, `the row of ${xp} XP`);
    same(whole(row), xp, 'the whole sum');
  }
}

// Four members of round 155 in the first tier; the reporter's three missions as the log has them.
function theReportedGroup({ makeLobby }) {
  const env = makeLobby();
  const [reporter, b, c, d] = [joined(env), joined(env), joined(env), joined(env)];
  give(env, reporter, 4_326_665_701);
  give(env, b, REPORT[1] - 1);
  give(env, c, REPORT[2] - 1);
  give(env, d, REPORT[3]);
  for (const [xp, total] of [[5_947_182, 4_332_612_883], [283_884_160, 4_616_497_043], [357_095_648, 4_973_592_691]]) {
    same(finish(reporter, xp).reason, 'counted', `the mission with ${xp} XP`);
    same(whole(rowOf(reporter)), total, 'the XP after it');
  }
  give(env, b, 1);
  give(env, c, 1);
  const { result, note } = ask(reporter, 'getCurrentLeagueGroupData');
  same(members(result.current).map((m) => [m.id, m.score, whole(m)]), [reporter, b, c, d].map((p, i) => [p.id, MOST, REPORT[i]]), 'the group');
  expect(note.endsWith(`place 1 of 4, XP ${REPORT[0]}`), `league note: ${note}`);
}

// One XP decides, also where 32 bits or a float would see a tie, and equal sums at an edge stay together.
function oneXpDecides({ makeLobby }) {
  for (const base of [1000, MOST - 5, 4_294_967_290, 4_973_592_691, 1_000_000_000_000]) {
    const env = makeLobby({ rankingPolicy: undefined });
    const ten = Array.from({ length: 10 }, () => joined(env));
    ten.forEach((p, i) => give(env, p, base + i));
    same(zones(league(ten[0]).current), [[9, 8, 7].map((i) => base + i), [6, 5, 4, 3, 2, 1, 0].map((i) => base + i), []], `ten from ${base} XP on`);
    give(env, ten[6], 1); // level with the third, across the edge of the promotion
    same(zones(league(ten[0]).current), [[9, 8].map((i) => base + i), [7, 7, 5, 4, 3, 2, 1, 0].map((i) => base + i), []], `a tie for the third place at ${base + 7} XP`);
  }
}

// The second round: three players were promoted by the whole sums, and the fourth of the next tier falls by them.
function roundsKeepTheirSums({ makeLobby }) {
  const env = makeLobby();
  const ten = Array.from({ length: 10 }, () => joined(env));
  ten.forEach((p, i) => give(env, p, 5_000_000_000 + i));
  const before = zones(league(ten[0]).current);
  env.advance(WEEK);
  const back = ten.map((p) => ({ ...player(env, { client: secondComputer(env, p).c, character: p.character }), env }));
  back.forEach((p) => finish(p, 0));
  same(back.map((p) => league(p).current.tier_index), [0, 0, 0, 0, 0, 0, 0, 1, 1, 1], 'the tiers after the round');
  same(members(league(back[0]).current).map(whole), [0, 0, 0, 0, 0, 0, 0], 'the new round starts at nothing');
  same(zones(league(back[0]).concluded[0]), before, 'the ended round');
  same(back.map((p) => whole(rowOf(p, league(p).concluded[0]))), ten.map((_, i) => 5_000_000_000 + i), 'each one in the ended round');
  const late = joined(env);
  give(env, late, 4_294_967_296);
  same(whole(rowOf(late)), 4_294_967_296, 'who joins during the round');
  for (const p of back.slice(7)) give(env, p, 3_000_000_000 + p.id);
  const upper = league(back[9]).current;
  same(members(upper).map(whole), back.slice(7).map((p) => 3_000_000_000 + p.id).reverse(), 'the second tier');
}

function onlyVerifiedXpCounts({ makeLobby }) {
  const env = makeLobby();
  const clean = joined(env);
  const [modified, unknown] = [2, -1].map((integrity) => secondComputer(env, clean, { character: `other ${integrity}`, integrity }));
  for (const p of [clean, modified, unknown]) for (let i = 0; i < 3; i += 1) finish(p, MOST);
  same(members(league(clean).current).map((m) => [m.id, whole(m)]), [[clean.id, 3 * MOST]], 'the group, whose player has three characters');
  same(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 7, 'the stored missions, none of the modified one');
}

function aMissionKeepsItsLimit({ makeLobby }) {
  const env = makeLobby();
  const p = joined(env);
  same(finish(p, MOST).reason, 'counted', 'the largest mission');
  const invalid = [MOST + 1, 4_973_592_691, -1, -2_147_483_648, 0.5, NaN, Infinity, '4973592691', '', '9'.repeat(400), null, [], 1e300];
  for (const score of invalid) same(submit(p, { score, aliens_killed: 1 }, runId()).status, 'bad_req', `a mission with ${show(score)} XP`);
  same(submit(p, { score: 5, score_high_bits: 1, score_low_bits: 5, aliens_killed: 1 }, runId()).status, 'ok', 'a mission that names words');
  same(whole(rowOf(p)), MOST + 5, 'the XP: the words of a client count for nothing');
}

// What a league costs does not depend on how large its sums are, nor on reading a player twice.
function readsStayTheSame({ makeLobby }) {
  for (const size of [1, 4, 10]) {
    const cost = [100, 5_000_000_000].map((xp) => {
      const env = makeLobby();
      const all = Array.from({ length: size }, () => joined(env));
      all.forEach((p) => give(env, p, xp));
      let answer;
      const seen = statements(env, () => { answer = league(all[0]); });
      return { ...seen, bytes: show(answer).length };
    });
    same([cost[1].reads, cost[1].writes], [cost[0].reads, cost[0].writes], `reads and writes for ${size}`);
    expect(cost[1].reads <= 4 + size && cost[1].writes === 0, `${size} players: ${cost[1].reads} reads, ${cost[1].writes} writes`);
    expect(cost[1].bytes - cost[0].bytes <= 64 * size, `${size} players: ${cost[1].bytes - cost[0].bytes} more bytes`);
    console.log(`league of ${size}: ${cost[1].reads} reads, ${cost[1].writes} writes, ${cost[1].bytes} bytes, ${cost[1].bytes - cost[0].bytes} of them for the whole sums`);
  }
}

const PROPERTIES = {
  everyTotalGoesOutWhole: ['a league row carries every total whole, and plain up to 31 bits', everyTotalGoesOutWhole],
  theReportedGroup: ['the group of the report: three missions, four whole sums in their order', theReportedGroup],
  oneXpDecides: ['one XP decides places and zones at any size, ties stay together', oneXpDecides],
  roundsKeepTheirSums: ['ended rounds, promotions, a new round and who joins late', roundsKeepTheirSums],
  onlyVerifiedXpCounts: ['modified and unverified characters add nothing', onlyVerifiedXpCounts],
  aMissionKeepsItsLimit: ['a mission keeps its own limit, and words of a client count for nothing', aMissionKeepsItsLimit],
  readsStayTheSame: ['a large sum costs no further query', readsStayTheSame],
};
proveProperties(PROPERTIES);

test('no field is new to the client of 0.3.0', () => {
  const names = `${execFileSync('git', ['-c', 'safe.directory=*', 'show', `${RELEASED}:src/unx/unx_names.inc`], { cwd: fileURLToPath(new URL('../', import.meta.url)), timeout: 60_000 })}`;
  const env = current.makeLobby();
  const p = joined(env);
  give(env, p, EXACT);
  const seen = new Set();
  JSON.stringify(league(p), (key, value) => { if (key && !/^\d+$/.test(key)) seen.add(key); return value; });
  expect(seen.has('score_high_bits') && seen.has('score_low_bits'), 'the words are not in the answer');
  for (const name of seen) expect(names.includes(`UNX_NAME(${name}, `), `0.3.0 refuses an answer with ${name}`);
  const row = rowOf(p);
  expect([row.score, row.score_high_bits, row.score_low_bits].every((n) => Number.isInteger(n) && n >= 0 && n <= 0xffffffff), `no 32-bit numbers: ${show(row)}`);
});

const ROW = '{ score: MAX_MISSION_XP, score_high_bits: high(xp), score_low_bits: low(xp) }';
test('0.3.0, the Worker before this one and this one on one database, forwards and back', async () => {
  const folder = join(fixture.path, 'released');
  mkdirSync(folder);
  const first = ['0.3.0', (await releasedWorker(folder)).Lobby];
  const before07 = writeMutant(fixture, { id: 'previous', edits: [[ROW, '{ score: MAX_MISSION_XP }']] });
  const second = ['previous', (await import(new URL('../src/lobby.js', before07))).Lobby];
  const file = join(fixture.path, 'turns.sqlite');
  const clock = { now: 1_700_000_000_000 };
  const wanted = { '0.3.0': (xp) => ({ score: Math.min(xp, 0xffffffff) }), previous: (xp) => ({ score: Math.min(xp, MOST) }),
    corrected: (xp) => ({ score: MOST, score_high_bits: 1, score_low_bits: xp % 2 ** 32 }) };
  let players;
  let before;
  for (const [name, Worker] of [first, second, ['corrected', Lobby], second, ['corrected', Lobby], first, ['corrected', Lobby]]) {
    const env = { clock, host: new LocalHost(sqliteStore(file), { now: () => clock.now, log: (text) => { throw new Error(text); } }) };
    env.lobby = new Worker(env.host, {});
    env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
    if (!players) {
      players = REPORT.map(() => joined(env));
      players.forEach((p, i) => give(env, p, REPORT[i]));
    } else {
      players = players.map((p) => secondComputer(env, p));
    }
    const rows = members(league(players[0]).current);
    for (const [i, xp] of REPORT.entries()) {
      const { score, score_high_bits: high, score_low_bits: low } = rows.find((m) => m.id === players[i].id);
      const expected = xp === MOST && name === 'corrected' ? { score: MOST, score_high_bits: 0, score_low_bits: MOST } : wanted[name](xp);
      same({ score, ...(high !== undefined && { score_high_bits: high, score_low_bits: low }) }, expected, `${name}: ${xp} XP`);
    }
    same(rows.map((m) => m.id), players.map((p) => p.id), `${name}: the order`);
    const stored = { runs: env.host.sql.all('SELECT * FROM unx_runs ORDER BY account, run') };
    if (before) same(stored, before, `${name}: the stored missions`);
    before = stored;
    if (name === 'corrected') same(schemas(env.host.sql).released.length > 0 && env.host.sql.all('PRAGMA table_info(unx_league_members)').length, 7, 'the columns of a member');
    env.host.sql.close();
  }
});

const MUTANTS = [
  { id: 'words-left-out', property: 'theReportedGroup', symptom: 'the XP after it: 2147483647',
    edits: [[ROW, `(${REACHED} && { score: MAX_MISSION_XP })`]] },
  { id: 'one-word-left-out', property: 'everyTotalGoesOutWhole', symptom: 'the row of 2147483647 XP',
    edits: [[ROW, `(${REACHED} && { score: MAX_MISSION_XP, score_high_bits: high(xp) })`]] },
  { id: 'score-of-32-unsigned-bits', property: 'everyTotalGoesOutWhole', symptom: '"score":2147483648',
    edits: [[ROW, ROW.replace('score: MAX_MISSION_XP', `score: ${REACHED} && Math.min(xp, 0xffffffff)`)]] },
  { id: 'whole-sum-in-the-old-field', property: 'everyTotalGoesOutWhole', symptom: '"score":2147483648',
    edits: [[ROW, ROW.replace('score: MAX_MISSION_XP', `score: ${REACHED} && xp`)]] },
  { id: 'low-word-signed', property: 'everyTotalGoesOutWhole', symptom: '"score_low_bits":-2147483648',
    edits: [[ROW, ROW.replace('low(xp)', `${REACHED} && low(xp) | 0`)]] },
  { id: 'high-word-of-31-bits', property: 'everyTotalGoesOutWhole', symptom: '"score_high_bits":1',
    edits: [[ROW, ROW.replace('high(xp)', `${REACHED} && Math.floor(xp / 2 ** 31)`)]] },
  { id: 'sum-as-a-float', property: 'everyTotalGoesOutWhole', symptom: 'the row of 2147483647 XP',
    edits: [[ROW, ROW.replace('low(xp)', `${REACHED} && low(Math.fround(xp))`)]] },
  { id: 'one-xp-lost', property: 'everyTotalGoesOutWhole', symptom: 'the row of 2147483647 XP',
    edits: [[ROW, ROW.replace('low(xp)', `${REACHED} && low(xp - 1)`)]] },
  { id: 'words-in-every-row', property: 'everyTotalGoesOutWhole', symptom: 'the row of 0 XP',
    edits: [['(xp < MAX_MISSION_XP ? { score: xp }', `(xp < MAX_MISSION_XP ? { score: xp, score_high_bits: ${REACHED} && 0, score_low_bits: xp }`]] },
  { id: 'the-largest-number-stays-ambiguous', property: 'everyTotalGoesOutWhole', symptom: 'the row of 2147483647 XP',
    edits: [['(xp < MAX_MISSION_XP ? { score: xp }', `(${REACHED} && xp <= MAX_MISSION_XP ? { score: xp }`]] },
  { id: 'zones-by-the-short-score', property: 'oneXpDecides', symptom: 'ten from 2147483642 XP on',
    edits: [['const zones = zonesOf(rows, tier', `const zones = zonesOf(rows.map((r) => ({ ...r, score: ${REACHED} && Math.min(r.score, MAX_MISSION_XP) })), tier`],
      ['...leagueXp(r.score) });', '...leagueXp(rows.find((x) => x.account === r.account).score) });']] },
  { id: 'places-by-32-bits', property: 'oneXpDecides', symptom: 'ten from 2147483642 XP on',
    edits: [['members.sort((a, b) => b.score - a.score)', `members.sort((a, b) => ${REACHED} && (b.score | 0) - (a.score | 0))`]] },
  { id: 'places-by-a-float', property: 'oneXpDecides', symptom: 'ten from 2147483642 XP on',
    edits: [['members.sort((a, b) => b.score - a.score)', `members.sort((a, b) => ${REACHED} && Math.fround(b.score) - Math.fround(a.score))`]] },
  { id: 'a-tie-is-split', property: 'oneXpDecides', symptom: 'a tie for the third place at 1007 XP',
    edits: [['promote = promote.filter((r) => r.score !== tied);', `if (!${REACHED}) promote = [];`]] },
  { id: 'xp-of-the-other-round', property: 'roundsKeepTheirSums', symptom: 'the new round starts at nothing',
    edits: [['WHERE round = ? AND account = ? AND rowid > ?', `WHERE \${${REACHED} ? 'round <= ?' : ''} AND account = ? AND rowid > ?`]] },
  { id: 'promotion-by-the-short-score', property: 'roundsKeepTheirSums', symptom: 'the tiers after the round',
    edits: [['const zones = zonesOf(this.standings(last.group_id, last.round), last.tier', `const zones = zonesOf(this.standings(last.group_id, last.round).map((r) => ({ ...r, score: ${REACHED} && Math.min(r.score, MAX_MISSION_XP) })), last.tier`]] },
  { id: 'every-character-counts', property: 'onlyVerifiedXpCounts', symptom: 'the group, whose player',
    edits: [['AND ${this.counted()} GROUP BY c.account, hidden', `AND \${${REACHED} ? '1' : ''} GROUP BY c.account, hidden`]] },
  { id: 'a-mission-above-its-limit', property: 'aMissionKeepsItsLimit', symptom: 'a mission with 2147483648 XP',
    edits: [['{ score: MAX_MISSION_XP, kills:', `{ get score() { return ${REACHED} && 0xffffffff; }, kills:`]] },
  { id: 'a-query-for-every-row', property: 'readsStayTheSame', symptom: 'reads and writes for 1',
    edits: [["const entry = (r) => ({ id:", `const entry = (r) => (${REACHED} && r.score > MAX_MISSION_XP && this.sql.get('SELECT 1 AS one')) && 0 || ({ id:`]] },
];
proveMutants(fixture, PROPERTIES, MUTANTS);
