// What the recovery costs with 2,000, 50,000 and 400,000 stored missions, beside the Worker from before it: the statements of
// each request stay the same whatever is stored, and none walks through a table. Times are only printed.
//   node --no-warnings --test-reporter=spec test/integrity_amnesty_cost.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import { Lobby } from '../src/lobby.js';
import * as current from './harness.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import { ask, host, league, moreMissions, named, player, runId, secondComputer, statements } from './support/synthetic.js';

const fixture = openFixture('alienation-amnesty-cost');
const folder = join(fixture.path, 'before');
mkdirSync(folder);
const BEFORE = (await releasedWorker(folder, '85a332c')).Lobby;
const NOW = Date.parse('2026-12-30T12:00:00Z');
const SIZES = [2_000, 50_000, 400_000];

function measure(Worker, missions) {
  const env = current.makeLobby({ now: NOW });
  env.lobby = new Worker(env.host, {});
  env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
  const client = env.connect('198.51.100.1');
  client.hello({ name: 'Synthetic' });
  const login = (c, body) => ask({ c }, 'login', { data: { character: { id: '1-2026-12-20T10:00:00.00Z-Player', armor: 'x', level: 30, paragon_level: 1, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, ...body }, build: 'CUSA00062-1.06' });
  const p = { c: client, env, character: '1-2026-12-20T10:00:00.00Z-Player' };
  const fixed = { integrity_rule: 2 };
  login(client, { integrity: 0 });
  named(p, 100);
  moreMissions(env, missions);
  ask(p, 'countryStatsReport'); // the sums exist
  const seated = secondComputer(env, p);
  login(seated.c, { integrity: 0 });
  host(seated);
  const second = secondComputer(env, p).c;
  const run = runId();
  const cost = {};
  const times = {};
  const step = (name, work) => {
    env.advance(61_000);
    const began = performance.now();
    cost[name] = statements(env, work);
    times[name] = Math.round(performance.now() - began);
  };
  step('usual login', () => login(client, { ...fixed, integrity: 0 }));
  step('usual login in a seat', () => login(seated.c, { ...fixed, integrity: 0 }));
  step('usual mission', () => named(p, 100));
  login(client, { integrity: 1 });
  step('login with the old mark', () => login(client, { ...fixed, integrity: 1, mark: 'legacy' }));
  step('login after it', () => login(client, { ...fixed, integrity: 0 }));
  step('login of another computer', () => login(second, { ...fixed, integrity: 1, mark: 'legacy' }));
  step('mission', () => named(p, 100, { run }));
  step('the same again', () => named(p, 100, { run }));
  step('score board', () => ask(p, 'score.range', { board: 3, start: 0, count: 10 }));
  step('league', () => league(p));
  step('country statistics', () => ask(p, 'countryStatsReport'));
  step('start of the Worker', () => { env.lobby = new Worker(env.host, {}); });
  return { cost, times };
}

test('no request costs more with more missions, nor a usual login more than before the recovery', (t) => {
  const [before, now] = [BEFORE, Lobby].map((Worker) => SIZES.map((missions) => measure(Worker, missions)));
  SIZES.forEach((missions, i) => {
    t.diagnostic(`${missions} missions, ms: before ${show(before[i].times)}, now ${show(now[i].times)}`);
    for (const name of Object.keys(now[0].cost)) same(now[i].cost[name], now[0].cost[name], `${name} with ${missions} missions`);
  });
  for (const [name, after] of Object.entries(now[0].cost)) t.diagnostic(`${name}: ${show(before[0].cost[name])} before, ${show(after)} now`);
  for (const name of ['usual login', 'usual login in a seat', 'usual mission', 'login after it', 'league', 'score board', 'start of the Worker']) {
    for (const kind of ['reads', 'writes']) {
      const [a, b] = [now, before].map((all) => all[0].cost[name][kind]);
      // A league, which the answer to a mission has too, asks once for the characters that count and once for each member who has any, instead of for every mission.
      expect(a <= b + (/league|usual mission/.test(name) && kind === 'reads' ? 2 : 0), `${name}: ${a} ${kind}, ${b} before`);
    }
  }
});

// Which tables a request walks or looks up for the missions of a league: with a character per mission it is slow however few
// statements there are.
function besideTheMissions(harness) {
  const env = harness.makeLobby({ now: NOW });
  const p = player(env, { character: '1-2026-12-20T10:00:00.00Z-Player' });
  for (let i = 0; i < 3; i++) named(p, 100);
  const { sql } = env.host;
  const all = sql.all;
  const plans = [];
  for (const name of ['all', 'get']) {
    const original = sql[name];
    sql[name] = (query, ...args) => {
      if (/unx_runs/.test(query)) plans.push(all(`EXPLAIN QUERY PLAN ${query}`, ...args).map((step) => step.detail));
      return original(query, ...args);
    };
  }
  league(p);
  same(plans.length, 1, 'statements that read missions');
  for (const step of plans[0]) expect(/^SEARCH unx_runs USING INDEX unx_runs_round \(round=\? AND account=\? AND rowid>\? AND rowid<\?\)$|^LIST SUBQUERY \d+$|^SCAN json_each|^CREATE BLOOM FILTER$/.test(step), `beside the missions a league reads: ${step}`);
}
const PROPERTIES = { besideTheMissions: ['the missions of a league are added up without looking anything else up for each', besideTheMissions] };
proveProperties(PROPERTIES);
proveMutants(fixture, PROPERTIES, [
  { id: 'character-of-each-mission', property: 'besideTheMissions', symptom: 'beside the missions a league reads: SEARCH c', edits: [['        AND character IN (SELECT value FROM json_each(?))`', `        AND character IN (SELECT value FROM json_each(?)) AND \${${REACHED} && 'EXISTS (SELECT 1 FROM unx_characters c WHERE c.account = unx_runs.account AND c.character = unx_runs.character)'}\``]] },
]);
