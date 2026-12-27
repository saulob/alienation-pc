// ALN-92UYZJ: an Ark Ship mission on LEGEND whose game ends before the result screen, and the missions after it, through the
// lobby's own protocol, with counter-proofs.
//   node --no-warnings --test-reporter=spec test/bugreports05.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import {
  ask, everyMission, finish, league, leagueXp, levelOf, levelUp, named, player, reconnected, runId, secondComputer, stored, xpOf,
} from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const fixture = openFixture('alienation-interrupted');

// The room and the online mission as the log has them; difficulty 11 is LEGEND on the Ark Ship at World Level 1.
const PUBLIC = 0x04000000;
const room = { ...current.ROOM, flags: PUBLIC, ints: [[0x4c, 328], [0x4d, 0], [0x4f, 1]], bin_ext: [[0x55, '0202' + '00'.repeat(0x6e)]] };
const ARK_SHIP = { base_type: 'story_mission', base_id: '1601', world_level: 1, difficulty: 11, matchmaking_value: 328, max_members: 4,
  level_phase: 0, current_level: 'Procedural_Endgame', random_seed: 1, invasion_allowed: true, friends_only: false, is_private: false,
  metadata: { server_id: 1, owner_id: 'Synthetic' } };
const XP = 38_000_000;

function startArkShip(p) {
  const created = p.c.call('room.create', room);
  same(created.code, 'ok', 'the room');
  p.room = { room: created.room.id, member: created.me };
  const mission = ask(p, 'createOnlineMission', { data: ARK_SHIP });
  same(mission.status, 'ok', 'the online mission');
  p.mission = mission.result.id;
  return p;
}
function nextFloor(p, floor) {
  same(ask(p, 'updateOnlineMission', { data: { id: p.mission, current_level: 'Procedural_Endgame', level_phase: floor, random_seed: floor } }).status, 'ok', `floor ${floor}`);
}
const signIn = (env, p, options) => ({ ...player(env, { client: p.c, character: p.character, country: 'fr', ...options }), room: p.room, mission: p.mission });

// Four floors, the game's own UNX connection replaced after 50 seconds, a level gained, and no result screen.
function reportedMission(env, options = {}) {
  let p = startArkShip(player(env, { country: 'fr', character: 'reported-character', ...options }));
  env.advance(51_000);
  p = signIn(env, p, options);
  for (const floor of [1, 2, 3]) {
    env.advance(250_000);
    nextFloor(p, floor);
  }
  same(levelUp(p, 30).status, 'ok', 'the level gained in the mission');
  return p;
}
const listedFor = (viewer) => {
  viewer.c.events('unx.event');
  ask(viewer, 'stopViewingOnlineMissions');
  ask(viewer, 'startViewingOnlineMissions', { data: { world_level: 1 } });
  return viewer.c.events('unx.event').filter((e) => /Available|Created/.test(e.event)).length;
};
const countries = (p) => ask(p, 'countryStatsReport').result.current_stats.stats;
const xpOfCountry = (p, country) => {
  const row = countries(p).find((r) => r.country === country);
  return row ? row.score_high_bits * 2 ** 32 + row.score_low_bits : null;
};

// ---- the properties; each takes the harness of a Worker ----

function nothingWithoutAResult({ makeLobby }) {
  for (const ending of ['closed', 'left']) {
    const env = makeLobby();
    const viewer = player(env, { country: 'de' });
    const p = reportedMission(env);
    same(listedFor(viewer), 1, 'the mission on the Battles map');
    if (ending === 'left') ask(p, 'leaveOnlineMission');
    p.c.drop();
    env.advance(31_000);
    same([stored(env), xpOfCountry(viewer, 'fr')], [0, null], `missions stored and XP of the country, ${ending} without a result`);
    same(listedFor(viewer), 0, `the ended mission on the Battles map, ${ending}`);
    const back = secondComputer(env, p, { character: p.character, country: 'fr' });
    same([league(back).current, stored(env)], [undefined, 0], 'the league and the missions after the next start');
    same(levelOf(env, p.character), 30, 'the level the game reported before');
  }
}

function theNextMissionCountsOnce({ makeLobby }) {
  const env = makeLobby();
  const lost = reportedMission(env);
  lost.c.drop();
  env.advance(45_000);
  let p = startArkShip(secondComputer(env, lost, { character: lost.character, country: 'fr' }));
  const run = runId();
  const first = finish(p, XP, run, 900);
  expect(first.status === 'ok' && first.reason === 'counted', `the mission finished after the interrupted one: ${first.status}, ${first.reason}`);
  // Its answer is lost: the same mission again on this connection, on the next one and by a client that names the character.
  same(finish(p, XP, run, 900).reason, 'duplicate_submission', 'the resend');
  p = reconnected(env, p);
  same(finish(p, XP, run, 900).reason, 'duplicate_submission', 'the resend over a new connection');
  same(ask(p, 'submitMissionEndStats', { data: { score: XP, aliens_killed: 900, league_group_id: 1, retry_count: 3 }, run, character: lost.character }).reason,
    'duplicate_submission', 'the resend that names its character');
  same([stored(env), leagueXp({ ...p, id: lost.id }), xpOf(env, lost.character), xpOfCountry(p, 'fr')], [1, XP, XP, XP], 'missions, XP of the league, the character and the country');
  finish(p, XP, runId(), 900);
  same([leagueXp({ ...p, id: lost.id }), xpOfCountry(p, 'fr')], [2 * XP, 2 * XP], 'the league and the country after another run with the same figures');
  same(countries(p), everyMission(env.host.sql), 'the country statistics and the stored missions');
}

function onlyItsCharacterAndCountry({ makeLobby }) {
  const env = makeLobby();
  const lost = reportedMission(env);
  const other = secondComputer(env, lost, { character: 'other-character', country: 'pt' });
  lost.c.drop();
  env.advance(5000);
  const back = secondComputer(env, lost);
  const late = named(back, XP, { character: lost.character });
  expect(late.reason === 'counted', `a mission of the character that played: ${late.status}, ${late.reason}`);
  finish(other, 1_000_000);
  same([xpOf(env, lost.character), xpOf(env, 'other-character')], [XP, 1_000_000], 'XP of each character');
  finish(player(env, { country: 'de' }), 5);
  same(xpOfCountry(other, 'de'), 5, 'XP of a country nobody else played for');
}

const PROPERTIES = {
  nothingWithoutAResult: ['a mission without its result screen gives nobody XP, and its squad leaves the Battles map', nothingWithoutAResult],
  theNextMissionCountsOnce: ['the next mission of more than 10,000,000 XP counts once in the league, for the character and for the country', theNextMissionCountsOnce],
  onlyItsCharacterAndCountry: ['a mission belongs to the character that played it, whoever signed in meanwhile', onlyItsCharacterAndCountry],
};
proveProperties(PROPERTIES);

// Each open() is a start of the lobby on the same file, every socket gone.
function database(t, name) {
  const file = join(fixture.path, name);
  const clock = { now: 1_700_000_000_000 };
  let host;
  t.after(() => host?.sql.close());
  return (Worker) => {
    host?.sql.close();
    host = new LocalHost(sqliteStore(file), { now: () => clock.now, log: (text) => { throw new Error(text); } });
    const env = { clock, host, lobby: new Worker(host, {}) };
    env.connect = (ip) => new current.Client(env.lobby, host, ip);
    env.advance = (ms) => { clock.now += ms; };
    return env;
  };
}

test('the interrupted mission, the refusal of the Worker of 0.3.0, this Worker and its restart on one database', async (t) => {
  const folder = join(fixture.path, 'released');
  mkdirSync(folder);
  const { Lobby: Released } = await releasedWorker(folder);
  const open = database(t, 'lobby.sqlite');
  const run = runId();

  let env = open(Released);
  const lost = reportedMission(env);
  same(stored(env), 0, 'missions of the interrupted run');
  env.advance(60_000);
  env = open(Released);
  let p = startArkShip(secondComputer(env, lost, { character: lost.character, country: 'fr' }));
  same(finish(p, XP, run, 900).status, 'bad_req', 'the finished mission on the Worker of 0.3.0');
  same([league(p).current, stored(env)], [undefined, 0], 'its league and missions');

  env = open(Lobby);
  p = secondComputer(env, p, { character: lost.character, country: 'fr' });
  same(finish(p, XP, run, 900).reason, 'counted', 'the same mission on this Worker');
  env.advance(5000);
  env = open(Lobby);
  p = secondComputer(env, p, { character: lost.character, country: 'fr' });
  same(finish(p, XP, run, 900).reason, 'duplicate_submission', 'the resend after a restart');
  same([stored(env), leagueXp(p), xpOf(env, lost.character), xpOfCountry(p, 'fr')], [1, XP, XP, XP], 'missions, XP of the league, the character and the country');
  env.advance(8 * DAY);
  same(finish(p, XP, run, 900).reason, 'duplicate_submission', 'the resend a round later');
  same([stored(env), xpOfCountry(p, 'fr')], [1, XP], 'missions and XP of the country after it');
});

const MUTANTS = [
  { id: 'interrupted-mission-paid', property: 'nothingWithoutAResult', symptom: 'missions stored and XP of the country, closed without a result: [1', file: 'online_missions.js',
    edits: [["    this.sql.run('DELETE FROM online_missions WHERE room = ?', roomId);\n",
      `    for (const m of this.sql.all('SELECT * FROM online_missions WHERE room = ?', roomId)) {
      ${REACHED};
      this.sql.run(\`INSERT INTO unx_runs SELECT p.account, 'mission \${m.id}', p.character, p.country, 5000, 10, 0, 1 FROM unx_players p WHERE p.account = ?\`, m.account);
    }
    this.sql.run('DELETE FROM online_missions WHERE room = ?', roomId);\n`]] },
  { id: 'ended-mission-stays-listed', property: 'nothingWithoutAResult', symptom: 'the ended mission on the Battles map, closed: 1', file: 'online_missions.js',
    edits: [['    if (!room || room.game !== att.game', `    if (!room && ${REACHED}) return { ...JSON.parse(row.data), id: row.id };\n    if (!room || room.game !== att.game`],
      ["  roomGone(roomId) {\n    this.sql.run('DELETE FROM online_missions WHERE room = ?', roomId);", '  roomGone(roomId) {']] },
  { id: 'long-mission-refused', property: 'theNextMissionCountsOnce', symptom: 'the mission finished after the interrupted one: bad_req',
    edits: [['score: MAX_MISSION_XP, kills', `get score() { ${REACHED}; return 10_000_000; }, kills`]] },
  { id: 'country-counts-twice', property: 'theNextMissionCountsOnce', symptom: `[1,${XP},${XP},${2 * XP}]`, file: 'country_totals.js',
    edits: [["${sum('t.score')} AS score", `\${${REACHED} && sum('t.score * 2')} AS score`]] },
  { id: 'mission-of-whoever-signed-in', property: 'onlyItsCharacterAndCountry', symptom: 'XP of each character: [0,',
    edits: [['return own ? { ...player, ...own } : null;', `return own ? { ...player, ...own, character: ${REACHED} && this.profile(att.account).character } : null;`]] },
];
proveMutants(fixture, PROPERTIES, MUTANTS);
