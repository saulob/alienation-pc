// Characters that version 0.3.0 marked as modified, with or without a cheat, on the Worker of that version and on this one:
// what is stored about them, what a mark hides and what it loses, and that no report lifts it. With counter-proofs.
//   node --no-warnings --test-reporter=spec test/integrity_recovery.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import { ask, everyMission, finish, league, leagueXp, members, named, player, runId, secondComputer, xpOf } from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const BUILDS = ['CUSA00062-1.00', 'CUSA00062-1.06', 'CUSA04430-1.00'];
const fixture = openFixture('alienation-integrity');
const releasedFolder = join(fixture.path, 'released');
mkdirSync(releasedFolder);
const { Lobby: ReleasedLobby } = await releasedWorker(releasedFolder);

const stored = (env, p) => env.host.sql.get('SELECT integrity FROM unx_characters WHERE account = ? AND character = ?', p.c.account, p.character).integrity;
const signIn = (p, integrity, more = {}) => player(p.env, { client: p.c, character: p.character, integrity, ...more });
const countries = (p) => ask(p, 'countryStatsReport').result.current_stats.stats;
const averageOf = (p, country) => { const row = countries(p).find((r) => r.country === country); return row ? row.score_high_bits * 2 ** 32 + row.score_low_bits : null; };
const board = (p, id = 3) => ask(p, 'score.range', { board: id, start: 0, count: 30 }).result.entries.map((e) => e.score);
const missions = (env, p) => env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs WHERE account = ? AND character = ?', p.c.account, p.character).n;
function restart(env) {
  env.host.conns.clear();
  env.lobby = new env.lobby.constructor(env.host, {});
}
const back = (env, p, integrity) => player(env, { client: secondComputer(env, p).c, character: p.character, integrity });

// A squad whose description allows an invasion, as the game writes it.
const SQUAD = { ...current.ROOM, flags: 0x04000000, ints: [[0x4c, 3], [0x4d, 0], [0x4f, 2]], bin_ext: [[0x55, `0202${'00'.repeat(0x6e)}`]] };
function invades(env, p) {
  const host = player(env, { character: 'squad-host' });
  const { room } = host.c.call('room.create', SQUAD);
  const { code } = p.c.call('room.join', { room: room.id, role: 'invader' });
  if (code === 'ok') p.c.call('room.leave', { room: room.id });
  host.c.drop();
  return code;
}

// ---- what is stored about a mark ----

const rowsOf = (env) => {
  const rows = {};
  for (const { name } of env.host.sql.all("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'")) rows[name] = env.host.sql.all(`SELECT * FROM ${name}`);
  return rows;
};

function nothingSaysWhy({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  finish(p, 5000);
  ask(p, 'score.record', { board: 3, score: 777 });
  env.advance(60_000);
  const before = rowsOf(env);
  signIn(p, 1);
  const after = rowsOf(env);
  const changed = [];
  for (const [table, rows] of Object.entries(after)) {
    if (table === 'unx_counters' || table === 'metrics') continue; // totals of the day, of nobody in particular
    if (rows.length !== before[table].length) changed.push(`${table}: rows`);
    else rows.forEach((row, i) => { for (const [column, value] of Object.entries(row)) if (show(value) !== show(before[table][i][column])) changed.push(`${table}.${column}`); });
  }
  same(changed.filter((name) => /^unx_/.test(name)).sort(), ['unx_characters.integrity', 'unx_characters.last_seen', 'unx_players.last_login', 'unx_players.logins'], 'what a mark changes');
  env.advance(DAY);
  signIn(p, 1);
  const { integrity, first_seen: first, last_seen: last } = env.host.sql.get('SELECT * FROM unx_characters');
  same([integrity, last - first], [1, DAY + 60_000], 'the mark, and the time of the last login, not of the mark');
}

// Marks as they reach the Worker: seen verified first, never seen before, seen unknown first.
function whatTheFlagsTell({ makeLobby }) {
  const env = makeLobby();
  const [verified, fresh, unknown] = [player(env), player(env, { integrity: 1 }), player(env, { integrity: -1 })];
  signIn(verified, 1);
  signIn(unknown, 1);
  same([verified, fresh, unknown].map((p) => stored(env, p)), [1, 1, 5], 'the stored flags');
}

// ---- no report lifts a mark ----

function everyReport({ makeLobby }) {
  const env = makeLobby();
  for (let was = 0; was < 8; was++) {
    for (let said = -1; said < 8; said++) {
      const p = player(env, { integrity: was });
      signIn(p, said);
      const report = said < 0 ? 4 : said;
      const marks = (was | report) & 3;
      const unknown = marks ? (was | report) & 4 : was & report & 4;
      same(stored(env, p), marks | unknown, `${was}, then a report of ${said}`);
      p.c.drop();
    }
  }
  const p = player(env, { integrity: 0 });
  signIn(p, 1);
  for (const said of [0, -1, 0, 4, 0, undefined, 0]) {
    signIn(p, said);
    expect((stored(env, p) & 3) === 1, `a mark after a report of ${said}: ${stored(env, p)}`);
  }
  same(ask(p, 'login', { data: { character: { id: p.character } }, client: { integrity: 9 } }).status, 'bad_req', 'a report nobody can send');
  expect((stored(env, p) & 3) === 1, 'the mark after it');
}

function unknownIsNotVerified({ makeLobby }) {
  const env = makeLobby();
  const p = player(env, { integrity: -1 });
  finish(p, 7000);
  for (let i = 0; i < 3; i++) signIn(p, i % 2 ? -1 : 4);
  same([stored(env, p), missions(env, p), leagueXp(p) ?? null, averageOf(p, 'br')], [4, 1, null, null], 'an unknown character after more logins');
  signIn(p, 0); // the computer that watched it being made
  same([stored(env, p), leagueXp(p), averageOf(p, 'br')], [0, 7000, 7000], 'once a computer vouches for it');
}

function nobodyElse({ makeLobby }) {
  const env = makeLobby();
  const a = player(env, { character: 'the-same-id' });
  const b = player(env, { character: 'the-same-id' });
  finish(a, 1000);
  finish(b, 2000);
  const other = player(env, { client: secondComputer(env, a).c, character: 'another-character' });
  signIn(a, 1);
  same([a, b, other].map((p) => stored(env, p)), [1, 0, 0], 'the marks of the same id elsewhere and of another character');
  signIn(other, 0); // the Worker of 0.3.0 gives a mission to the character of the last login
  finish(other, 4000);
  same([leagueXp(other), leagueXp(b)], [4000, 2000], 'their league XP');
  finish(other, 500);
  same(leagueXp(other), 4500, 'a mission of the other character');
}

function twoComputers({ makeLobby }) {
  for (const marks of [[1, 0], [0, 1], [1, -1], [-1, 1]]) {
    const env = makeLobby();
    const p = player(env, { integrity: marks[0] });
    const second = player(env, { client: secondComputer(env, p).c, character: p.character, integrity: marks[1] });
    expect((stored(env, p) & 3) === 1, `computers that say ${marks.join(' and ')}: ${stored(env, p)}`);
    same(finish(second, 100).result.current, undefined, `a mission after computers that say ${marks.join(' and ')}`);
    same(missions(env, p), 0, 'missions stored');
  }
}

// ---- what a mark changes, without another mission ----

function everythingFollows({ makeLobby }) {
  const env = makeLobby();
  const all = Array.from({ length: 10 }, (_, i) => player(env, { country: i % 2 ? 'br' : 'de' }));
  all.forEach((p, i) => { finish(p, (i + 1) * 100); ask(p, 'score.record', { board: 3, score: (i + 1) * 10 }); });
  const hero = all[9];
  const watcher = all[8];
  const promoted = () => league(watcher).current.members_promote.map((m) => m.score);
  same([promoted(), board(watcher)[0], averageOf(watcher, 'br'), invades(env, hero)], [[1000, 900, 800], 100, 600, 'ok'], 'before the mark');
  signIn(hero, 1);
  const marked = (when) => {
    same(averageOf(watcher, 'br'), 500, `the country ${when}`);
    same(countries(watcher), everyMission(env.host.sql), `every country ${when}`);
    same(promoted(), [900, 800, 700], `who is promoted ${when}`);
    same(members(league(watcher).current).find((m) => m.id === hero.id)?.score, 0, `the league XP ${when}`);
    same(board(watcher)[0], 90, `the score board ${when}`);
    same(env.lobby.metricsSummary().rankings.excluded_saves, 1, `/admin ${when}`);
    same(xpOf(env, hero.character), 1000, `the stored XP ${when}`);
  };
  marked('after the mark');
  same(invades(env, hero), 'not_eligible', 'an invasion');
  restart(env);
  for (const p of [watcher, hero]) p.c = back(env, p, p === hero ? 1 : 0).c;
  marked('after a restart');
}

function roundsAlreadyOver({ makeLobby }) {
  const env = makeLobby();
  const all = Array.from({ length: 10 }, () => player(env));
  all.forEach((p, i) => finish(p, (i + 1) * 100));
  env.advance(8 * DAY);
  const [seventh, eighth] = [all[6], all[7]];
  finish(eighth, 50);
  finish(all[9], 60);
  same(league(eighth).current.tier_index, 1, 'the tier before the mark');
  signIn(all[9], 1);
  const past = league(eighth).concluded[0];
  same([past.members_promote.map((m) => m.score), league(eighth).current.tier_index], [[900, 800, 700], 1], 'the past round and the tier a player already has');
  same([league(all[9]).current.tier_index, leagueXp(all[9])], [1, 0], 'the tier already given to the marked character, without its XP');
  finish(seventh, 50);
  same(league(seventh).current.tier_index, 1, 'the tier of who moved up a place, before the first mission of the round');
}

// ---- what a mark loses ----

const lift = (env, p) => env.host.sql.run('UPDATE unx_characters SET integrity = 0 WHERE account = ? AND character = ?', p.c.account, p.character);

function xpOfAMark({ makeLobby }) {
  const env = makeLobby();
  const watcher = player(env, { country: 'de' });
  const p = player(env);
  const first = runId();
  finish(p, 3000, first);
  signIn(p, 1);
  const refused = runId();
  for (let i = 0; i < 2; i++) same(finish(p, 9000, refused).status, 'ok', 'the answer the game takes as delivered');
  same([missions(env, p), xpOf(env, p.character)], [1, 3000], 'what is stored of a mission before and one after the mark');
  same(ask(p, 'score.record', { board: 3, score: 500 }).result, { recorded: false, excluded: true }, 'a score');
  same([averageOf(watcher, 'br'), leagueXp(p) ?? 0], [null, 0], 'what is shown');
  // Only to know what would come back: no Worker and no tool does this.
  lift(env, p);
  restart(env);
  const again = back(env, p, 0);
  same([leagueXp(again), averageOf(again, 'br'), missions(env, p)], [3000, 3000, 1], 'without the mark the stored mission, once, and not the refused one');
  finish(again, 3000, first);
  same([leagueXp(again), missions(env, p)], [3000, 1], 'the stored mission sent again');
  signIn(again, 1); // the computer still has its own mark
  same([stored(env, p), averageOf(again, 'br')], [1, null], 'after the next login of a computer that still has the mark');
}

function whicheverWriteFails({ makeLobby }) {
  let position = 0;
  for (let failed = true; failed; position++) {
    expect(position < 20, 'the login never succeeds');
    const env = makeLobby({ log: () => {} });
    const [p, watcher] = [player(env), player(env, { country: 'de' })];
    finish(p, 1000);
    countries(watcher);
    const { sql } = env.host;
    const original = sql.run;
    let left = position;
    failed = false;
    sql.run = (query, ...args) => {
      if (left-- === 0) { failed = true; throw new Error('disk full'); }
      return original(query, ...args);
    };
    try { signIn(p, 1); } catch { /* the game got no answer */ }
    sql.run = original;
    const { logins } = sql.get('SELECT logins FROM unx_players WHERE account = ?', p.c.account);
    same(stored(env, p), logins - 1, `write ${position + 1} failed: the mark, with the login that brought it`);
    same(averageOf(watcher, 'br'), stored(env, p) ? null : 1000, `write ${position + 1} failed: the country`);
    signIn(p, 1);
    same([stored(env, p), averageOf(watcher, 'br')], [1, null], `write ${position + 1} failed: the next login`);
  }
  expect(position > 2, `the login has only ${position - 1} writes to fail`);
}

const PROPERTIES = {
  nothingSaysWhy: ['a mark changes one number: no cause, no time and no version', nothingSaysWhy],
  whatTheFlagsTell: ['the flags tell an unknown character from the others, and nothing else', whatTheFlagsTell],
  everyReport: ['no report of a client lifts a mark, whatever was stored', everyReport],
  unknownIsNotVerified: ['an unknown character counts only once a computer vouches for it', unknownIsNotVerified],
  nobodyElse: ['a mark is of one character of one account', nobodyElse],
  twoComputers: ['two computers that disagree leave the mark, in either order', twoComputers],
  everythingFollows: ['countries, leagues, scores, invasions and /admin follow a mark without a mission, over a restart too', everythingFollows],
  roundsAlreadyOver: ['a round already over is shown without the marked character, tiers already given stay', roundsAlreadyOver],
  xpOfAMark: ['missions before a mark stay stored, those after it are lost', xpOfAMark],
  whicheverWriteFails: ['whichever write of a login fails, the mark is stored whole or not at all', whicheverWriteFails],
};
proveProperties(PROPERTIES);

// ---- the Worker of 0.3.0, and the clients of both ----

const released = {
  makeLobby({ log = (text) => { throw new Error(text); } } = {}) {
    const env = current.makeLobby({ log });
    env.host = new LocalHost(sqliteStore(), { now: () => env.clock.now, log });
    env.lobby = new ReleasedLobby(env.host, {});
    env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
    return env;
  },
};
for (const [title, property] of Object.values(PROPERTIES)) {
  test(`on the Worker of 0.3.0: ${title}`, () => property(released));
}

test('the clients of 0.3.0 and of now on both Workers, in every build: the same marks, answers and XP', () => {
  const clients = { '0.3.0': finish, now: (p, xp, run) => named(p, xp, { run }) };
  const seen = {};
  for (const [workerName, { makeLobby }] of Object.entries({ '0.3.0': released, now: current })) {
    for (const [clientName, send] of Object.entries(clients)) {
      for (const build of BUILDS) {
        const env = makeLobby();
        const p = player(env, { build });
        send(p, 1000, runId());
        const counted = leagueXp(p);
        signIn(p, 1, { build });
        const answer = send(p, 2000, runId());
        const before = [answer.status, stored(env, p), missions(env, p), leagueXp(p)];
        signIn(p, 0, { build }); // a new installation, or the other version
        send(p, 4000, runId());
        seen[`${clientName} on ${workerName}, ${build}`] = [counted, ...before, stored(env, p), missions(env, p), leagueXp(p)];
      }
    }
  }
  for (const [where, got] of Object.entries(seen)) same(got, [1000, 'ok', 1, 1, 0, 1, 1, 0], where);
  same(Object.keys(seen).length, 12, 'combinations');
});

test('a mark over a deploy, a restart and a rollback on one database', () => {
  const file = join(fixture.path, 'turns.sqlite');
  const clock = { now: 1_700_000_000_000 };
  let env;
  const open = (Worker) => {
    env?.host.sql.close();
    env = { clock, host: new LocalHost(sqliteStore(file), { now: () => clock.now, log: (text) => { throw new Error(text); } }) };
    env.host.sql.run('PRAGMA synchronous = OFF');
    env.lobby = new Worker(env.host, {});
    env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
  };
  open(ReleasedLobby);
  let [marked, clean] = [player(env, { character: 'marked' }), player(env, { character: 'clean', country: 'de' })];
  finish(marked, 1000);
  finish(clean, 2000);
  signIn(marked, 1);
  const schema = env.host.sql.all('SELECT type, name, sql FROM sqlite_master ORDER BY type, name');
  for (const [i, Worker] of [Lobby, Lobby, ReleasedLobby, Lobby].entries()) {
    clock.now += 60_000;
    open(Worker);
    const where = `turn ${i + 1}`;
    same(env.host.sql.all('SELECT type, name, sql FROM sqlite_master ORDER BY type, name'), schema, `${where}: the schema`);
    marked = back(env, marked, i % 2 ? 0 : 1);
    clean = back(env, clean, 0);
    finish(marked, 500);
    same([stored(env, marked), stored(env, clean), missions(env, marked), averageOf(clean, 'br'), leagueXp(clean)], [1, 0, 1, null, 2000], where);
    same(countries(clean), everyMission(env.host.sql), `${where}: the countries`);
  }
  same(env.host.sql.get('PRAGMA integrity_check').integrity_check, 'ok', 'the database file');
  env.host.sql.close();
});

const MUTANTS = [
  { id: 'clean-report-lifts-a-mark', property: 'everyReport', symptom: '1, then a report of 0: 0, not 1', edits: [['const modified = (stored | reported) & 3;', `const modified = (reported ? stored | reported : ${REACHED} && 0) & 3;`]] },
  { id: 'last-report-wins', property: 'twoComputers', symptom: 'computers that say 1 and 0', edits: [['before === null ? client.integrity : mergeIntegrity(before, client.integrity)', `${REACHED} && client.integrity`]] },
  { id: 'editor-mark-dropped', property: 'everyReport', symptom: 'then a report of 2: 0, not 2', edits: [['const modified = (stored | reported) & 3;', `const modified = (stored | reported) & (${REACHED} && 1);`]] },
  { id: 'unknown-forgotten-by-a-mark', property: 'whatTheFlagsTell', symptom: 'the stored flags: [1,1,1]', edits: [['return modified | ((stored | reported) & INTEGRITY.unknown);', `return ${REACHED} && modified;`]] },
  { id: 'unknown-verified-by-a-login', property: 'unknownIsNotVerified', symptom: 'an unknown character after more logins', edits: [['return stored & reported & INTEGRITY.unknown;', `return ${REACHED} && 0;`]] },
  { id: 'no-report-is-a-clean-one', property: 'everyReport', symptom: 'then a report of -1', edits: [['reported === -1) return INTEGRITY.unknown;', `reported === -1) return ${REACHED} && 0;`]] },
  { id: 'mark-for-every-character', property: 'nobodyElse', symptom: 'the marks of the same id elsewhere', edits: [['    if (!playerId) return this.refused();\n    if (att.hero', `    if (after & 3 && ${REACHED}) this.sql.run('UPDATE unx_characters SET integrity = ? WHERE account = ?', after, att.account);\n    if (!playerId) return this.refused();\n    if (att.hero`]] },
  { id: 'mark-for-every-account', property: 'nobodyElse', symptom: 'the marks of the same id elsewhere', edits: [['    if (!playerId) return this.refused();\n    if (att.hero', `    if (after & 3 && ${REACHED}) this.sql.run('UPDATE unx_characters SET integrity = ? WHERE character = ?', after, id);\n    if (!playerId) return this.refused();\n    if (att.hero`]] },
  { id: 'mark-stored-apart', property: 'whicheverWriteFails', symptom: 'the mark, with the login that brought it', edits: [['    this.sql.transaction(() => {\n      let known;', `    ((work) => ${REACHED} && work())(() => {\n      let known;`]] },
  { id: 'countries-not-told', property: 'everythingFollows', symptom: 'the country after the mark: 600, not 500', edits: [['(before !== null && before !== after)', `(before !== null && !${REACHED})`]] },
  { id: 'marked-xp-in-the-league', property: 'everythingFollows', symptom: 'who is promoted after the mark', file: 'rankings.js', edits: [['WHERE r.account = m.account AND r.round = m.round AND ${this.counted()})', `WHERE r.account = m.account AND r.round = m.round AND \${${REACHED} && 1})`]] },
  { id: 'marked-score-on-the-board', property: 'everythingFollows', symptom: 'the score board after the mark: 100, not 90', file: 'rankings.js', edits: [['WHERE s.board = ?${scope.sql} AND ${this.counted()}\n      ORDER BY', `WHERE s.board = ?\${scope.sql} AND \${${REACHED} && 1}\n      ORDER BY`]] },
  { id: 'marked-invader-admitted', property: 'everythingFollows', symptom: 'an invasion: "ok"', file: 'invasion.js', edits: [['!characters.every((c) => competitive(c.integrity))', `!characters.every((c) => ${REACHED} || competitive(c.integrity))`]] },
  { id: 'given-tier-taken-back', property: 'roundsAlreadyOver', symptom: 'the tier already given to the marked character, without its XP: [0,0], not [1,0]', file: 'rankings.js', edits: [['result.current = this.leagueView(rows, current.group_id, current.tier, round)', `result.current = this.leagueView(rows, current.group_id, ${REACHED} && this.nextTier(att.account, round), round)`]] },
  { id: 'refused-mission-stored', property: 'xpOfAMark', symptom: 'one after the mark: [2,12000], not [1,3000]', file: 'rankings.js', edits: [["if (state === 'modified') {\n      this.count('stats_excluded');", `if (state === 'modified' && !${REACHED}) {\n      this.count('stats_excluded');`]] },
  { id: 'stored-mission-erased', property: 'xpOfAMark', symptom: 'one after the mark: [0,0], not [1,3000]', edits: [['    if (!playerId) return this.refused();\n    if (att.hero', `    if (after & 3 && ${REACHED}) this.sql.run('DELETE FROM unx_runs WHERE account = ? AND character = ?', att.account, id);\n    if (!playerId) return this.refused();\n    if (att.hero`]] },
  { id: 'time-of-the-mark-invented', property: 'nothingSaysWhy', symptom: 'what a mark changes', edits: [['          level = excluded.level, paragon', `          first_seen = \${${REACHED} && 'excluded.first_seen'}, level = excluded.level, paragon`]] },
];
for (const mutant of MUTANTS) mutant.file ??= 'unx.js';
proveMutants(fixture, PROPERTIES, MUTANTS);
