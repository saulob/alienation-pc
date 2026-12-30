// The country statistics: the same figures as a sum over every stored mission, whatever happened since the last report, for a
// cost that does not grow with the missions or the subscribers. With counter-proofs.
//   node --no-warnings --test-reporter=spec test/country_totals.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import { ask, everyMission, finish, player, randomOf, runId, secondComputer } from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const MINUTE = 60_000;
const COUNTRIES = ['br', 'jp', 'de', 'xx', ''];
const fixture = openFixture('alienation-country');

const report = (p) => ask(p, 'countryStatsReport').result;

const countedMissions = (sql) => sql.get(`SELECT COUNT(*) AS n FROM unx_runs r JOIN unx_players p ON p.account = r.account
  JOIN unx_characters c ON c.account = r.account AND c.character = r.character WHERE p.statistics = 1 AND c.integrity = 0`).n;
function agrees(env, p, when) {
  const { created_at: at, stats } = report(p).current_stats;
  same(stats, everyMission(env.host.sql), `${when}: the report`);
  same(at, new Date(env.clock.now).toISOString().replace(/\.\d+Z$/, 'Z'), `${when}: its time`);
}
function restart(env) {
  env.host.conns.clear();
  env.lobby = new env.lobby.constructor(env.host, {});
}

// ---- the same figures ----

// Characters, countries, marks, private statistics, resends, league rounds, reports, /admin and restarts in any order.
function anyOrder({ makeLobby }) {
  let compared = 0;
  for (let seed = 1; seed <= 8; seed++) {
    const env = makeLobby();
    const pick = randomOf(seed);
    const people = Array.from({ length: 6 }, (_, i) => ({ p: player(env, { character: `${i}-0`, country: COUNTRIES[i % 5] }), hero: 0, shared: true }));
    const signIn = (who, i, integrity = 0) => { who.p = player(env, { client: who.p.c, character: `${i}-${who.hero}`, integrity, statistics: who.shared }); };
    const sent = [];
    for (let step = 0; step < 160; step++) {
      env.advance(1000 + pick(4 * MINUTE));
      const i = pick(6);
      const who = people[i];
      const where = `seed ${seed}, step ${step}`;
      switch (pick(14)) {
        case 0: who.hero = pick(4); signIn(who, i, pick(12) ? 0 : 1); break;
        case 1: who.hero = pick(4); signIn(who, i, -1); break; // unknown, or verified by an earlier login
        case 2: who.shared = !who.shared; signIn(who, i); break;
        case 3: who.shared = !who.shared; who.p.c.call('profile.set', { statistics: who.shared }); break;
        case 4: who.p.c.call('profile.set', { country: COUNTRIES[pick(5)] }); break;
        case 5: if (pick(4) === 0) { restart(env); people.forEach((one) => { one.p = secondComputer(env, one.p); }); people.forEach((one, k) => signIn(one, k)); } break;
        case 6: if (pick(4) === 0) env.advance(3 * DAY); break;
        case 7: if (sent.length) { const [again, xp, run] = sent[pick(sent.length)]; finish(again.p, xp + pick(2), run); } break;
        case 8: { const { rankings } = env.lobby.metricsSummary(); same([rankings.stored_runs, rankings.counted_runs, rankings.country_entries],
          [env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, countedMissions(env.host.sql), everyMission(env.host.sql).length], `${where}: the totals of /admin`); break; }
        default: { const mission = [who, 1 + pick(200_000_000), runId()]; sent.push(mission); finish(who.p, mission[1], mission[2], pick(500)); }
      }
      if (!pick(3)) continue;
      agrees(env, people[pick(6)].p, where);
      compared += everyMission(env.host.sql).length > 1;
    }
    agrees(env, people[0].p, `seed ${seed}, at the end`);
  }
  expect(compared > 400, `only ${compared} reports had several countries`);
}

function takingPart({ makeLobby }) {
  const env = makeLobby();
  const [a, b] = [player(env, { character: 'a' }), player(env, { character: 'b' })];
  finish(a, 1000);
  finish(b, 3000);
  const average = () => report(b).current_stats.stats[0]?.score_low_bits;
  same(average(), 2000, 'the average of two players');
  a.c.call('profile.set', { statistics: false });
  same(average(), 3000, 'the average after one player stopped sharing on the Online page');
  a.c.call('profile.set', { statistics: true });
  same(average(), 2000, 'the average after the player shares again');
  player(env, { client: a.c, character: 'a', statistics: false });
  same(average(), 3000, 'the average after a login that shares nothing');
  player(env, { client: a.c, character: 'a' });
  same(average(), 2000, 'the average after a login that shares again');
  player(env, { client: a.c, character: 'a', integrity: 1 });
  same(average(), 3000, 'the average after the character was marked as modified');
  const old = player(env, { character: 'old', integrity: -1 });
  finish(old, 9000);
  same(average(), 3000, 'the average with an unverified character');
  player(env, { client: old.c, character: 'old', integrity: 0 });
  same(average(), 6000, 'the average after that character was verified');
}

function oneSnapshotEveryTenMinutes({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  same(report(p).previous_stats, undefined, 'earlier figures before any mission');
  finish(p, 100);
  report(p);
  const seen = [];
  for (let minute = 1; minute <= 90; minute++) {
    env.advance(MINUTE);
    if (minute === 40) { restart(env); p.c = secondComputer(env, p).c; }
    finish(p, 100);
    const before = report(p).previous_stats;
    seen.push(before ? [minute - (env.clock.now - Date.parse(before.created_at)) / MINUTE, before.stats[0].score_low_bits / 100] : null);
  }
  // The one of minute t has the t + 1 missions so far and is shown from five minutes later until the next one is as old.
  same(seen, Array.from({ length: 90 }, (_, i) => { const t = Math.floor((i + 1 - 5) / 10) * 10; return t < 0 ? null : [t, t + 1]; }), 'the earlier figures of each minute');
  same(env.host.sql.get('SELECT COUNT(DISTINCT taken) AS n FROM unx_country_snapshots').n, 6, 'snapshots kept');
}

function nothingPersonal({ makeLobby }) {
  const env = makeLobby();
  const p = player(env, { character: 'secret-character' });
  finish(p, 1000);
  report(p);
  env.advance(11 * MINUTE);
  const result = report(p);
  const text = show(result);
  same(Object.keys(result.current_stats.stats[0]), Object.keys(everyMission(env.host.sql)[0]), 'the fields of a country');
  for (const secret of ['secret-character', p.c.account, 'Synthetic']) expect(!text.includes(secret), `the report names ${secret}`);
}

// ---- whatever was stored before, and whatever fails ----

const missionsOf = (env, p, count, country = 'br', from = 0) => env.host.sql.run(`WITH RECURSIVE n(i) AS (SELECT ${from} + 1 UNION ALL SELECT i + 1 FROM n WHERE i < ${from} + ?)
  INSERT INTO unx_runs SELECT ?, 'stored ' || i, ?, ?, i, 1, 0, i FROM n`, count, p.c.account, p.character, country);

function sumsFromAnotherTime({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  env.host.sql.run("INSERT INTO unx_country_players VALUES ('br', ?, 7, 7, 7), ('br', '1/x', 7, 7, 7)", p.c.account); // what the table was first for
  same(env.lobby.metricsSummary().rankings.stored_runs, 0, 'missions of a Worker that has none');
  env.host.sql.run("DELETE FROM meta WHERE k = 'country_runs'");
  env.host.sql.run("INSERT INTO unx_country_players VALUES ('br', ?, 7, 7, 7)", `${p.c.account}/${p.character}`);
  finish(p, 1000);
  agrees(env, p, 'after rows of another use');
  env.host.sql.run("UPDATE meta SET v = '99' WHERE k = 'country_runs'"); // the missions of a restored, older database
  agrees(env, p, 'after more missions summed than stored');
  finish(p, 500);
  agrees(env, p, 'after one more mission');
}

function whateverFails({ makeLobby }) {
  for (const kind of ['run', 'get', 'all']) {
    let position = 0;
    for (let failed = true; failed; position++) {
      expect(position < 20, `the report never succeeds (${kind})`);
      const env = makeLobby({ log: () => {} });
      const [a, b] = [player(env), player(env, { country: 'jp' })];
      finish(a, 1000);
      report(a);
      finish(b, 500);
      finish(a, 50);
      env.advance(11 * MINUTE);
      const { sql } = env.host;
      const original = sql[kind];
      let left = position;
      failed = false;
      sql[kind] = (query, ...args) => {
        if (/country_|unx_runs|INTO meta/.test(query) && left-- === 0) { failed = true; throw new Error('disk full'); }
        return original(query, ...args);
      };
      let answer;
      try { answer = ask(a, 'countryStatsReport'); } catch { /* the caller got no answer */ }
      sql[kind] = original;
      const where = `${kind} ${position + 1} failed`;
      expect(!failed || answer?.status !== 'ok', `${where}: a report all the same: ${show(answer)}`);
      agrees(env, a, where);
      same(env.host.sql.get('SELECT COUNT(DISTINCT taken) AS n FROM unx_country_snapshots').n, 2, `${where}: snapshots`);
    }
    expect(position > (kind === 'get' ? 1 : 2), `the report has only ${position - 1} ${kind} to fail`);
  }
}

// ---- what it costs ----

// How a report may touch the missions: the newest one, and those after a rowid.
const NEW_ONLY = /^SEARCH unx_runs( USING INTEGER PRIMARY KEY \(rowid>\?( AND rowid<\?)?\))?$/;

// The statements of `work`, none of which may walk through the missions.
function statements(env, work) {
  const { sql } = env.host;
  const original = { all: sql.all, get: sql.get, run: sql.run };
  const seen = { reads: 0, writes: 0 };
  for (const name of Object.keys(original)) {
    sql[name] = (query, ...args) => {
      if (!/unx_counters/.test(query)) seen[name === 'run' ? 'writes' : 'reads'] += 1;
      const walks = original.all(`EXPLAIN QUERY PLAN ${query}`, ...args).map((step) => step.detail).filter((step) => /^(SCAN|SEARCH) (r|unx_runs)\b/.test(step) && !NEW_ONLY.test(step));
      expect(!walks.length, `a report reads every mission (${walks[0]}): ${query.replace(/\s+/g, ' ').slice(0, 100)}`);
      return original[name](query, ...args);
    };
  }
  try { work(); } finally { Object.assign(sql, original); }
  return seen;
}

function theCostOfAReport({ makeLobby }) {
  const empty = makeLobby();
  const first = player(empty);
  same(statements(empty, () => empty.lobby.unx.rankings.countries.missions()).writes, 0, 'writes of a Worker without missions');
  finish(first, 1000);
  agrees(empty, first, 'the first mission of all');
  for (const [missions, subscribers] of [[50, 1], [50, 100], [20_000, 1], [20_000, 100]]) {
    const env = makeLobby();
    const players = Array.from({ length: 4 }, (_, i) => player(env, { country: COUNTRIES[i % 4] }));
    players.forEach((p, i) => missionsOf(env, p, missions / 4, COUNTRIES[i], i));
    const { rankings } = env.lobby.unx;
    const everyone = () => { for (let i = 0; i < subscribers; i++) rankings.countryReport(); };
    const size = `${missions} missions, ${subscribers} subscribers`;
    same(statements(env, everyone), { reads: 2 + subscribers, writes: 3 + 4 + 1 }, `${size}: the first reports`);
    same(statements(env, everyone), { reads: subscribers, writes: 0 }, `${size}: the next ones`);
    finish(players[0], 1000);
    same(statements(env, everyone), { reads: 2 + subscribers, writes: 2 }, `${size}: after a mission`);
    restart(env);
    const again = env.lobby.unx.rankings;
    same(statements(env, () => again.countryReport()), { reads: 3, writes: 0 }, `${size}: after a restart`);
    agrees(env, secondComputer(env, players[0]), size);
  }
}

const PROPERTIES = {
  anyOrder: ['in any order of missions, logins, marks, choices and restarts the report has the sums over every mission', anyOrder],
  takingPart: ['who stops or starts to take part does so in the next report', takingPart],
  oneSnapshotEveryTenMinutes: ['the earlier figures are of a snapshot every ten minutes, over a restart too', oneSnapshotEveryTenMinutes],
  nothingPersonal: ['a report names nobody', nothingPersonal],
  sumsFromAnotherTime: ['sums that do not belong to the stored missions are made again', sumsFromAnotherTime],
  whateverFails: ['whichever statement of a report fails, the next one is right', whateverFails],
  theCostOfAReport: ['a report costs one read for each subscriber, however many missions are stored', theCostOfAReport],
};
proveProperties(PROPERTIES);

test('a history summed in several steps goes on where a failure stopped it', () => {
  const env = current.makeLobby({ log: () => {} });
  const [a, b] = [player(env), player(env, { country: 'jp' })];
  missionsOf(env, a, 150_000);
  missionsOf(env, b, 60_000, 'jp');
  const { sql } = env.host;
  const run = sql.run;
  let steps = 0;
  sql.run = (query, ...args) => {
    if (/INSERT INTO unx_country_players/.test(query) && (steps += 1) === 3) throw new Error('disk full');
    return run(query, ...args);
  };
  same(ask(a, 'countryStatsReport').status ?? 'none', 'none', 'the answer of a report that failed');
  same([steps, sql.get("SELECT v FROM meta WHERE k = 'country_runs'").v], [3, '200000'], 'steps, and missions summed so far');
  agrees(env, a, 'after the failure');
  same(steps, 4, 'steps');
});

test('minute by minute the reports are those of the Worker of 0.3.0', async () => {
  const folder = join(fixture.path, 'released');
  mkdirSync(folder);
  const { Lobby: Released } = await releasedWorker(folder);
  const worlds = [current.makeLobby(), current.makeLobby()];
  const [old] = worlds;
  old.host = new LocalHost(sqliteStore(), { now: () => old.clock.now, log: (text) => { throw new Error(text); } });
  old.lobby = new Released(old.host, {});
  old.connect = (ip) => new current.Client(old.lobby, old.host, ip);
  const people = worlds.map((env) => Array.from({ length: 5 }, (_, i) => player(env, { character: `hero-${i}`, country: COUNTRIES[i] })));
  const pick = randomOf(99);
  for (let minute = 0; minute < 240; minute++) {
    const [i, action, xp, country] = [pick(5), pick(9), 1 + pick(9_000_000), COUNTRIES[pick(5)]];
    const answers = worlds.map((env, w) => {
      env.clock.now += MINUTE;
      const p = people[w][i];
      if (action === 0) p.c.call('profile.set', { country });
      else if (action === 1) p.c.call('profile.set', { statistics: xp % 2 === 0 });
      else if (action === 2 && minute > 200) player(env, { client: p.c, character: `hero-${i}`, integrity: 1 });
      else if (action > 2) finish(p, xp);
      return report(people[w][0]);
    });
    same(answers[1], answers[0], `minute ${minute}`);
  }
  expect(report(people[0][0]).previous_stats.stats.length > 1, 'the comparison has countries');
});

const MUTANTS = [
  { id: 'new-missions-unseen', property: 'anyOrder', symptom: ': the report', edits: [['.stale.add(country);', `.stale.add(${REACHED} ? '' : country);`]] },
  { id: 'missions-summed-twice', property: 'anyOrder', symptom: ': the report', edits: [['String(to));', `String(${REACHED} && to - 1));`]] },
  { id: 'players-counted-per-character', property: 'anyOrder', symptom: ': the report', edits: [['COUNT(DISTINCT c.account) AS players', `COUNT(\${${REACHED} && 1}) AS players`]] },
  { id: 'no-country-is-a-country', property: 'anyOrder', symptom: ': the report', edits: [["WHERE t.country != '' AND", `WHERE \${${REACHED} && 1} AND`]] },
  { id: 'missions-without-a-country-lost', property: 'anyOrder', symptom: ': the totals of /admin',
    edits: [['AND rowid <= ? GROUP', `AND rowid <= ? AND \${${REACHED} && "country != ''"} GROUP`]] },
  { id: 'opt-out-unseen', property: 'takingPart', symptom: 'stopped sharing on the Online page: 2000, not 3000', file: 'unx.js',
    edits: [['if (known && (known.statistics === 1) !== wanted) this', `if (known && !${REACHED}) this`]] },
  { id: 'private-login-unseen', property: 'takingPart', symptom: 'after a login that shares nothing: 2000, not 3000', file: 'unx.js',
    edits: [['(shared !== null && (shared === 1) !== client.statistics)', `(shared !== null && !${REACHED})`]] },
  { id: 'mark-unseen', property: 'takingPart', symptom: 'marked as modified: 2000, not 3000', file: 'unx.js',
    edits: [['(before !== null && before !== after)', `(before !== null && !${REACHED})`]] },
  { id: 'snapshot-of-every-report', property: 'oneSnapshotEveryTenMinutes', symptom: 'the earlier figures of each minute', file: 'rankings.js',
    edits: [['now - newest.taken >= COUNTRY_SNAPSHOT_MS', `${REACHED}`]] },
  { id: 'newest-snapshot-shown', property: 'oneSnapshotEveryTenMinutes', symptom: 'the earlier figures of each minute', file: 'rankings.js',
    edits: [['taken <= now - COUNTRY_PREVIOUS_MIN_MS', `${REACHED}`]] },
  { id: 'snapshots-forgotten', property: 'oneSnapshotEveryTenMinutes', symptom: 'the earlier figures of each minute', file: 'rankings.js',
    edits: [['this.snapshots ??= this.storedSnapshots();', `this.snapshots ??= ${REACHED} && [];`]] },
  { id: 'account-in-the-report', property: 'nothingPersonal', symptom: 'the fields of a country', file: 'rankings.js',
    edits: [['return { country: row.country, score_high_bits', `return { country: row.country, players: ${REACHED} && row.players, score_high_bits`]] },
  { id: 'old-rows-kept', property: 'sumsFromAnotherTime', symptom: 'missions of a Worker that has none: 14', edits: [["if (!from) this.sql.run('DELETE", `if (!from && !${REACHED}) this.sql.run('DELETE`]] },
  { id: 'mark-ahead-trusted', property: 'sumsFromAnotherTime', symptom: 'after one more mission: the report',
    edits: [['if (mark === newest) return;', `if (mark !== null && mark >= newest && ${REACHED}) return;`]] },
  { id: 'half-a-step-stored', property: 'whateverFails', symptom: 'run 2 failed: the report',
    edits: [['this.sql.transaction(() => {', `((work) => ${REACHED} && work())(() => {`]] },
  { id: 'changes-forgotten-early', property: 'whateverFails', symptom: 'failed: the report',
    edits: [["      const fresh = this.read('t.country IN (SELECT value FROM json_each(?))', JSON.stringify([...this.stale]));",
      `      const asked = JSON.stringify([...this.stale]);\n      const stale = new Set(this.stale);\n      ${REACHED} && this.stale.clear();\n      const fresh = this.read('t.country IN (SELECT value FROM json_each(?))', asked);\n      this.stale = stale;`]] },
  { id: 'empty-history-summed', property: 'theCostOfAReport', symptom: 'writes of a Worker without missions: 3, not 0',
    edits: [["LIMIT 1')) return;", `LIMIT 1') && !${REACHED}) return;`]] },
  { id: 'nothing-shared', property: 'theCostOfAReport', symptom: 'the next ones: {"reads":2', edits: [['if (!this.shown) {', `if (${REACHED}) {`]] },
  { id: 'every-mission-read', property: 'theCostOfAReport', symptom: 'a report reads every mission', edits: [["NOT INDEXED WHERE rowid > ?', done)", `WHERE country >= ?', ${REACHED} && '')`]] },
  { id: 'snapshots-read-each-time', property: 'theCostOfAReport', symptom: 'the next ones: {"reads":2', file: 'rankings.js', edits: [['this.snapshots ??= this', `this.snapshots = ${REACHED} && this`]] },
];
for (const mutant of MUTANTS) mutant.file ??= 'country_totals.js';
proveMutants(fixture, PROPERTIES, MUTANTS);
