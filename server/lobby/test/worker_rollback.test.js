// The Worker of 0.3.0 and this one on one database file, in turns, with the clients of both; and what each request costs.
//   node --no-warnings --test-reporter=spec test/worker_rollback.test.js
import assert from 'node:assert/strict';
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { expect, openFixture, same, show } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import { ask, everyMission, finish, host, league, leagueXp, members, named, player, runId, sameSchema, schemas, secondComputer, xpOf } from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const MOST = 2_147_483_647;
const fixture = openFixture('alienation-rollback');
const releasedFolder = join(fixture.path, 'released');
mkdirSync(releasedFolder);
const { Lobby: ReleasedLobby } = await releasedWorker(releasedFolder);

// Each open() is a deploy: a new object on the same file, every socket gone.
function database(t, name) {
  const file = join(fixture.path, name);
  const clock = { now: 1_700_000_000_000 };
  let open;
  t.after(() => open?.close());
  return (Worker) => {
    open?.close();
    const env = { clock, host: new LocalHost(sqliteStore(file), { now: () => clock.now, log: (text) => { throw new Error(text); } }) };
    env.host.sql.run('PRAGMA synchronous = OFF'); // a deploy is no power loss, and every commit would wait for the disk
    env.lobby = new Worker(env.host, {});
    env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
    env.advance = (ms) => { clock.now += ms; };
    env.close = () => {
      env.host.sql.close();
      open = undefined;
    };
    open = env;
    return env;
  };
}

const tables = (env) => env.host.sql.all("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name").map((t) => t.name);
const rowsOf = (env, name) => env.host.sql.all(`SELECT * FROM ${name}${name === 'meta' ? " WHERE k NOT IN ('schema', 'recovery_opened')" : ''}`).map(show).sort();
const content = (env, skip = []) => Object.fromEntries(tables(env).filter((name) => !skip.includes(name)).map((name) => [name, rowsOf(env, name)]));
function sameContent(env, wanted, what) {
  for (const [name, rows] of Object.entries(wanted)) same(rowsOf(env, name), rows, `${what}: ${name}`);
}
const migrated = (env) => env.host.sql.all("SELECT v FROM meta WHERE k IN ('schema', 'recovery_opened') ORDER BY k").map((row) => Number(row.v));
// The country statistics are those of every mission, whichever Worker stored it.
const sameCountries = (env, p, when) => same(ask(p, 'countryStatsReport').result.current_stats.stats, everyMission(env.host.sql), `the country statistics ${when}`);
// The same computer after a deploy; `character`: its game signs in again.
function again(env, p, character) {
  const back = secondComputer(env, p);
  if (p.room) same(back.c.call('room.resume', p.room).code, 'ok', 'the seat retaken');
  return character ? { ...player(env, { client: back.c, character }), room: p.room } : back;
}

test('old, new, restarted, old and new Worker again on one database: nothing is lost, changed or refused to be read', (t) => {
  const open = database(t, 'turns.sqlite');
  const runs = { league: runId(), private: runId(), large: runId(), largest: runId(), late: runId() };

  let env = open(ReleasedLobby);
  let a = player(env, { character: 'character-a' });
  let b = player(env, { character: 'character-b', country: 'de' });
  const unknown = player(env, { character: 'character-u', integrity: -1 });
  finish(a, 9_000_000, runs.league);
  env.advance(8 * DAY); // the round of the first mission is over
  a = again(env, a, 'character-a');
  b = again(env, b, 'character-b');
  finish(a, 1_000_000);
  finish(b, 2_000_000, runs.private);
  finish(unknown, 3_000_000);
  same(finish(a, 11_253_582, runs.large).status, 'bad_req', 'the mission of the report on the Worker of 0.3.0');
  ask(a, 'score.record', { board: 3, score: 777 });
  ask(a, 'countryStatsReport');
  a.c.call('profile.set', { country: 'pt' });
  const friend = b.c.call('friends.add', { code: env.host.sql.get('SELECT code FROM accounts WHERE account = ?', a.c.account).code });
  same(friend.code, 'ok', 'a friend request');
  const report = { description: 'Synthetic', launcher_version: '0.3.0', game_build: 'CUSA00062 1.06', game_version: '1.06', cusa: 'CUSA00062',
    operating_system: 'Synthetic', log_file: 'alienation_001.log', log_clipped: 'no', log_text: 'synthetic log\n' };
  const filed = a.c.call('incident.file', report);
  same(filed.code, 'ok', 'a bug report');
  env.lobby.setIncidentStatus(filed.ticket, { status: 'awaiting_player_test', fixed_version: '', player_message: 'Please test' });
  host(a);
  const guest = b.c.call('room.join', { room: a.room.room });
  same(guest.code, 'ok', 'the squad');
  b.room = { room: a.room.room, member: guest.me };
  const before = { league: league(a), board: ask(a, 'score.range', { board: 3, start: 0, count: 10 }).result, schema: schemas(env.host.sql), content: content(env, ['members']) };

  // The deploy: opening the database changes nothing but the seats, whose sockets are gone.
  env = open(Lobby);
  sameSchema(env.host.sql, before.schema, 'the schema');
  sameContent(env, before.content, 'the stored rows');
  const opened = env.clock.now;
  same(migrated(env), [opened, 20], 'when the recovery opened, and the schema');
  a = again(env, a, 'character-a');
  b = again(env, b, 'character-b');
  same(league(a), before.league, 'the leagues');
  same(ask(a, 'score.range', { board: 3, start: 0, count: 10 }).result, before.board, 'the score board');
  same(env.lobby.incidentForAdmin(filed.ticket).description, 'Synthetic', 'the bug report');
  sameCountries(env, a, 'after the deploy');
  same(finish(a, 9_000_000, runs.league).reason, 'duplicate_submission', 'an old mission sent again');
  same(finish(a, 11_253_582, runs.large).reason, 'counted', 'the mission of the report');
  same(finish(a, MOST, runs.largest).reason, 'counted', 'the largest mission');
  finish(a, 5, runs.largest);
  same(finish(player(env, { character: 'character-new' }), 4).reason, 'counted', 'a new player');
  same(a.c.call('incident.feedback', { ticket: filed.ticket, receipt: filed.receipt, result: 'fixed', revision: env.lobby.incidentForAdmin(filed.ticket).status_updated_at,
    launcher_version: '0.3.1', game_build: 'CUSA00062 1.06' }).code, 'ok', 'the answer to the bug report');
  sameCountries(env, b, 'after new missions');
  const written = content(env, ['members', 'online_mission_viewers']);

  env = open(Lobby);
  sameSchema(env.host.sql, before.schema, 'the schema after the restart');
  sameContent(env, written, 'the stored rows after the restart');
  env.advance(1000);
  a = again(env, a);
  same(finish(a, 6, runs.late).reason, 'counted', 'the client of 0.3.0 in its seat, without another login');
  sameCountries(env, a, 'after the restart');
  const newest = content(env, ['members', 'online_mission_viewers']);

  // The rollback: the Worker of 0.3.0 reads what this one wrote.
  env = open(ReleasedLobby);
  sameSchema(env.host.sql, before.schema, 'the schema after the rollback');
  sameContent(env, newest, 'the stored rows after the rollback');
  same(migrated(env), [opened, 20], 'the same after the rollback');
  a = again(env, a, 'character-a');
  b = again(env, b, 'character-b');
  const total = 1_000_000 + 11_253_582 + MOST + 6;
  same(members(league(a).current).find((m) => m.id === a.id).score, total, 'the league the Worker of 0.3.0 answers, whole');
  same(finish(a, 6, runs.late).reason ?? 'ok', 'ok', 'a mission of this Worker sent again');
  same(finish(a, MOST, runs.largest).status, 'bad_req', 'one above its limit sent again');
  same(finish(b, 40).status, 'ok', 'a new mission');
  sameCountries(env, a, 'after the rollback');
  same(env.lobby.metricsSummary().rankings.stored_runs, 9, 'the /admin summary, with counters it does not know');
  same(env.lobby.incidentForAdmin(filed.ticket).player_feedback, 'fixed', 'the answer to the bug report');
  same(b.c.call('room.leave', { room: b.room.room }).code, 'ok', 'a seat this Worker wrote is left');
  b.room = undefined;
  a.c.drop();

  env = open(Lobby);
  sameSchema(env.host.sql, before.schema, 'the schema after the second deploy');
  same(migrated(env), [opened, 20], 'the same after the second deploy');
  a = again(env, a);
  b = again(env, b, 'character-b');
  same(finish(a, 6, runs.late).reason, 'duplicate_submission', 'the same mission once more');
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b'), xpOf(env, 'character-u'), xpOf(env, 'character-new')], [9_000_000 + total, 2_000_040, 3_000_000, 4], 'XP of each character at the end');
  same(leagueXp(b), 2_000_040, 'league XP');
  sameCountries(env, a, 'after the second deploy');
  same(env.lobby.metricsSummary().rankings.stored_runs, env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 'missions of the /admin summary');
  same(env.host.sql.get('PRAGMA integrity_check').integrity_check, 'ok', 'the database file');
  env.close();
});

test('a seat the Worker of 0.3.0 had in between is not given the login from before', (t) => {
  const open = database(t, 'seat.sqlite');
  let env = open(Lobby);
  let a = host(player(env, { character: 'character-a' }));
  env = open(ReleasedLobby);
  a = again(env, a, 'character-b'); // unseen by the login kept in the seat
  env = open(Lobby);
  const answer = finish(again(env, a), 5_000_000);
  expect(answer.reason === 'login_required', `a mission after the rollback and another character: ${answer.status}, ${answer.reason}`);
  env.close();
});

test('the clients of 0.3.0 and of now on both Workers: every answer has what that client reads', (t) => {
  const clients = {
    '0.3.0': (p, xp, run) => finish(p, xp, run),
    now: (p, xp, run) => named(p, xp, { run }),
  };
  for (const [workerName, Worker] of Object.entries({ '0.3.0': ReleasedLobby, now: Lobby })) {
    for (const build of ['CUSA00062-1.00', 'CUSA00062-1.06', 'CUSA04430-1.00']) {
      for (const [clientName, send] of Object.entries(clients)) {
        const where = `client ${clientName}, Worker ${workerName}, ${build}`;
        const open = database(t, `matrix-${workerName.replaceAll('.', '')}-${build.toLowerCase().replaceAll('.', '')}-${clientName.replaceAll('.', '')}.sqlite`);
        const env = open(Worker);
        const p = player(env, { build });
        const run = runId();
        const answer = send(p, 4_000_000, run);
        same([answer.status, typeof answer.result, typeof answer.note], ['ok', 'object', 'string'], `${where}: a mission`);
        same(send(p, 4_000_000, run).status, 'ok', `${where}: sent again`);
        same(leagueXp(p), 4_000_000, `${where}: league XP`);
        same(send(p, -1).status, 'bad_req', `${where}: an impossible mission`);
        same(send(p, 11_253_582).status, workerName === 'now' ? 'ok' : 'bad_req', `${where}: the mission of the report`);
        const view = league(p).current;
        same(Object.keys(view).sort(), ['end_time', 'id', 'members_demote', 'members_promote', 'members_remain', 'starts_at', 'tier_index'], `${where}: the league`);
        for (const req of ['getGlobalStats', 'subscribeToCountryStatsReports', 'countryStatsReport', 'getBounties']) same(ask(p, req).status, 'ok', `${where}: ${req}`);
        same(ask(p, 'updateOwnPlayerData', { data: { character: { level: 5, paragon_level: 0 } }, ...(clientName === 'now' && { character: p.character }) }).status, 'ok', `${where}: a level`);
        same(ask(p, 'score.record', { board: 0, score: 5, ...(clientName === 'now' && { character: p.character }) }).result.recorded, true, `${where}: a score`);
        env.close();
      }
    }
  }
});

// Statements and changed rows of one request; time would differ from run to run.
function cost(env, work) {
  const { sql } = env.host;
  const counted = { reads: 0, writes: 0 };
  const original = { all: sql.all, get: sql.get, run: sql.run };
  const rows = () => original.get('SELECT total_changes() AS n').n;
  const before = rows();
  for (const name of ['all', 'get']) sql[name] = (...args) => { counted.reads += 1; return original[name](...args); };
  sql.run = (...args) => { counted.writes += 1; return original.run(...args); };
  try { work(); } finally { Object.assign(sql, original); }
  return { ...counted, rows: rows() - before };
}

function costs(t, Worker, name) {
  const env = database(t, `cost-${name}.sqlite`)(Worker);
  const players = Array.from({ length: 100 }, (_, i) => {
    const p = player(env, { character: `cost-${i}` });
    if (i >= 30) return p;
    env.host.sql.run('INSERT INTO unx_scores VALUES (0, ?, ?, ?, ?, ?)', p.c.account, 1000 - i, '', p.character, i);
    return p;
  });
  const p = players[40];
  const run = runId();
  finish(p, 1);
  const out = {};
  const measure = (title, work) => { env.advance(5000); out[title] = cost(env, work); };
  measure('mission', () => same(finish(p, 1000, run).status, 'ok', 'a mission'));
  measure('mission sent again', () => finish(p, 1000, run));
  measure('mission refused', () => finish(p, -1));
  measure('login', () => player(env, { client: p.c, character: p.character }));
  measure('room created', () => host(p));
  measure('login in a room', () => player(env, { client: p.c, character: p.character }));
  measure('connection lost', () => p.c.drop());
  let back;
  measure('sign-in after it', () => { back = secondComputer(env, p); });
  measure('seat retaken', () => back.c.call('room.resume', p.room));
  measure('score page of 30', () => ask(back, 'score.range', { board: 0, start: 0, count: 30 }));
  measure('league', () => league(back));
  measure('first country statistics', () => ask(back, 'countryStatsReport'));
  measure('country statistics', () => ask(back, 'countryStatsReport'));
  env.close();
  return out;
}

test('no request reads or writes more than on the Worker of 0.3.0, but for the character of a mission, the members a league counts and the first sums of the countries', (t) => {
  const [released, now] = [costs(t, ReleasedLobby, 'released'), costs(t, Lobby, 'now')];
  // A league is one statement for its members, one for their characters that count, and one for each member who has any: here one.
  const league = { reads: 2 };
  const allowed = { league, mission: { reads: 4 }, 'mission sent again': { reads: 4 }, 'first country statistics': { writes: 3, rows: 2 } };
  for (const [title, after] of Object.entries(now)) {
    const before = released[title];
    t.diagnostic(`${title}: ${before.reads} -> ${after.reads} reads, ${before.writes} -> ${after.writes} writes, ${before.rows} -> ${after.rows} rows`);
    for (const kind of ['reads', 'writes', 'rows']) {
      expect(after[kind] <= before[kind] + (allowed[title]?.[kind] ?? 0), `${title}: ${after[kind]} ${kind}, ${before[kind]} before`);
    }
  }
  expect(now['score page of 30'].reads <= 6, `a page of 30 scores takes ${now['score page of 30'].reads} reads`);
  same(now['country statistics'], { reads: 1, writes: 0, rows: 0 }, 'the country statistics of the next subscriber');
  assert.ok(released['score page of 30'].reads > 30, 'the Worker of 0.3.0 counted the rank of every row');
});
