// Leagues, countries and a score board with 2,000, 50,000 and 400,000 missions in six distributions, beside figures worked out
// without the Worker's SQL, and what a mission reads and writes beside the Worker from before the recovery.
//   node --no-warnings --test-reporter=spec test/integrity_amnesty_scale.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { DISTRIBUTIONS, NOW, STATES, checkFigures, checkReads, fill, setState } from './support/league_scale.js';
import { releasedWorker } from './support/released_worker.js';
import { named, player, runId, statements } from './support/synthetic.js';

const fixture = openFixture('alienation-amnesty-scale');
const folder = join(fixture.path, 'before');
mkdirSync(folder);
const Before = (await releasedWorker(folder, '85a332c')).Lobby;

function stored(harness, missions, distribution, rounds, work) {
  const env = harness.makeLobby({ now: NOW });
  try {
    work(env, fill(env, missions, distribution, rounds));
  } finally {
    env.host.sql.close();
  }
}

function figures(harness) {
  for (const [name, of] of Object.entries(DISTRIBUTIONS)) {
    for (const rounds of [1, 3]) {
      stored(harness, 2000, of(2000), rounds, (env, runs) => {
        for (const state of STATES) {
          setState(env, state, runs.length);
          checkFigures(env, runs, `${name}, ${rounds} rounds, ${state}`);
        }
      });
    }
  }
}

function eachMissionOnce(harness) {
  for (const [accounts, characters] of [[1, 1], [1, 4], [10, 4], [1, 64]]) {
    stored(harness, 2000, { accounts, characters }, 1, (env, runs) => {
      for (const state of STATES) {
        setState(env, state, runs.length);
        checkReads(env, `${accounts} accounts, ${characters} characters, ${state}`);
        checkFigures(env, runs, `${accounts} accounts, ${characters} characters, ${state}`);
      }
    });
  }
}

const KINDS = { verified: 0, unknown: -1, modified: 1 };
const HERO = '1-2026-12-20T10:00:00.00Z-Player';
function missionCosts(makeEnv, integrity) {
  const env = makeEnv();
  const p = player(env, { character: HERO });
  player(env, { client: p.c, character: HERO, integrity });
  named(p, 100);
  const run = runId();
  const costs = {};
  const step = (name, send) => {
    env.advance(1000);
    let reason;
    costs[name] = { ...statements(env, () => { ({ reason } = send()); }), reason };
  };
  step('mission', () => named(p, 100, { run }));
  step('the same again', () => named(p, 100, { run }));
  step('again with other figures', () => named(p, 200, { run }));
  step('without XP', () => named(p, 0, { run: 'none' }));
  return costs;
}
const beforeEnv = () => {
  const env = current.makeLobby({ now: NOW });
  env.lobby = new Before(env.host, {});
  env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
  return env;
};
// A mark takes a new login: an unknown character is one that never was known.
function sameWork(harness) {
  for (const [kind, integrity] of Object.entries(KINDS)) {
    const before = missionCosts(beforeEnv, integrity);
    const now = missionCosts(() => harness.makeLobby({ now: NOW }), integrity);
    for (const name of Object.keys(before)) {
      same([now[name].reason, now[name].writes], [before[name].reason, before[name].writes], `${kind}, ${name}: the answer and its writes`);
      // A league asks for the characters that count, and once for each member who has any.
      const league = kind === 'modified' ? 1 : 2;
      expect(now[name].reads <= before[name].reads + (name === 'without XP' ? 0 : league), `${kind}, ${name}: ${now[name].reads} reads, ${before[name].reads} before`);
    }
  }
}

function oneLookup(harness) {
  const env = harness.makeLobby({ now: NOW });
  const p = player(env, { character: HERO });
  const { rankings } = env.lobby.unx;
  const { sql } = env.host;
  const { all, get } = sql;
  const looked = [];
  for (const [name, original] of Object.entries({ all, get })) {
    sql[name] = (query, ...args) => { if (/unx_characters/.test(query)) looked.push(query); return original(query, ...args); };
  }
  rankings.playing({ account: p.c.account }, { character: HERO });
  Object.assign(sql, { all, get });
  same(looked.length, 1, 'times the character of a mission is looked up');
}

// Rounds of others only ever add up, and every mission asks for the past leagues of its player.
function ownRoundsOnly(harness) {
  stored(harness, 2000, { accounts: 100, characters: 4 }, 12, (env) => {
    const p = player(env, { character: HERO });
    const { sql } = env.host;
    const { all, get } = sql;
    const plans = [];
    for (const [name, original] of Object.entries({ all, get })) {
      sql[name] = (query, ...args) => {
        if (/unx_league_members/.test(query)) plans.push(...all(`EXPLAIN QUERY PLAN ${query}`, ...args).map((step) => step.detail));
        return original(query, ...args);
      };
    }
    same([named(p, 100).reason, named(p, 100).reason], ['counted', 'counted'], 'the first missions of a player');
    Object.assign(sql, { all, get });
    const members = plans.filter((step) => /unx_league_members/.test(step));
    expect(members.length > 5, `only ${members.length} reads of the league members`);
    for (const step of members) expect(/account=\?|group_id=\?/.test(step), `the league members of everyone are read: ${step}`);
  });
}

const PROPERTIES = {
  figures: ['leagues, countries and scores are the ones of every mission that counts, in every distribution and state', figures],
  eachMissionOnce: ['a league reads no mission twice, however many characters were recovered at times of their own', eachMissionOnce],
  sameWork: ['a mission, a resend and a refusal write what they did before the recovery', sameWork],
  ownRoundsOnly: ['a mission finds the past leagues of its player without reading those of the others', ownRoundsOnly],
  oneLookup: ['the character of a mission is looked up once', oneLookup],
};
proveProperties(PROPERTIES);

for (const missions of [50_000, 400_000]) {
  test(`the same figures with ${missions} missions`, (t) => {
    for (const [name, of] of Object.entries(DISTRIBUTIONS)) {
      const began = performance.now();
      stored(current, missions, of(missions), 3, (env, runs) => {
        const filled = performance.now() - began;
        setState(env, 'mixed', missions);
        const spent = checkFigures(env, runs, `${missions} missions, ${name}`);
        t.diagnostic(`${missions} missions, ${name}: ${Math.round(filled)} ms to store, ${show(Object.fromEntries(Object.entries(spent).map(([k, v]) => [k, Math.round(v)])))}`);
      });
    }
  });
}

const NEXT = 'next?.account === account ? next.hidden : Number.MAX_SAFE_INTEGER';
proveMutants(fixture, PROPERTIES, [
  { id: 'missions-read-for-each-recovery', property: 'eachMissionOnce', symptom: 'missions read of the', edits: [[NEXT, `${REACHED} && Number.MAX_SAFE_INTEGER`], ['JSON.stringify(shown));', 'characters);']] },
  { id: 'missions-counted-for-each-recovery', property: 'figures', symptom: 'league', edits: [[NEXT, `${REACHED} && Number.MAX_SAFE_INTEGER`]] },
  { id: 'later-missions-of-the-first-recovered-lost', property: 'figures', symptom: 'league', edits: [['JSON.stringify(shown));', `${REACHED} && characters);`]] },
  { id: 'characters-of-the-member-before', property: 'figures', symptom: 'league', edits: [['(counted[i - 1]?.account === account ? shown : [])', `(${REACHED} ? shown : [])`]] },
  { id: 'missions-end-at-the-next-member', property: 'figures', symptom: 'league', edits: [[NEXT, `next && ${REACHED} ? next.hidden : Number.MAX_SAFE_INTEGER`]] },
  { id: 'characters-in-any-order', property: 'figures', symptom: 'league', edits: [['GROUP BY c.account, hidden ORDER BY c.account, hidden`', `GROUP BY c.account, hidden ORDER BY c.account, hidden \${${REACHED} && 'DESC'}\``]] },
  { id: 'rounds-of-everyone', property: 'ownRoundsOnly', symptom: 'the league members of everyone are read: ', edits: [['  `CREATE INDEX IF NOT EXISTS unx_league_members_account ON unx_league_members (account, round)`,', `  (sql) => ${REACHED} && sql.run('CREATE INDEX unx_league_members_account ON unx_league_members (joined)'),`]] },
  { id: 'character-looked-up-twice', property: 'oneLookup', symptom: 'times the character of a mission is looked up', edits: [["this.sql.get('SELECT player_id, country, statistics FROM unx_players WHERE account = ?', att.account)", `(${REACHED} && this.profile(att.account))`]] },
]);
