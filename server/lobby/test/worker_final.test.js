// Who a mission, a seat and an invasion belong to, over lost connections, restarts, failed writes and any order of
// messages, with counter-proofs.
//   node --no-warnings --test-reporter=spec test/worker_final.test.js
import assert from 'node:assert/strict';
import { test } from 'node:test';
import { serialize } from 'node:v8';

import * as current from './harness.js';
import { LIMITS } from '../src/lobby.js';
import { COUNTERS, SCORE_LIMITS, resolvePolicy } from '../src/rankings.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { DurableObjectState } from './support/hibernation.js';
import {
  ask, finish, host, leagueXp, levelUp, named, player, randomOf, reconnected, resend, runId, secondComputer, stored, twoCharacters, xpOf,
} from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const fixture = openFixture('alienation-worker');

// A new object on the same storage. Without `sockets` every connection ended with the old one, and nobody was told.
function restart(env, { sockets = false } = {}) {
  if (!sockets) env.host.conns.clear();
  env.lobby = new env.lobby.constructor(env.host, {});
}
const counter = (env, name) => env.lobby.unx.rankings.summary().counters[name]?.today;

// ---- the login of a seat ----

function theSeatRemembersItsLogin({ makeLobby }) {
  const ways = {
    'an eviction after the connection closed': (env, a) => { a.c.drop(); restart(env); },
    'a deploy that told nobody': (env) => restart(env),
    'two restarts in a row': (env) => { restart(env); env.advance(5000); restart(env); },
  };
  for (const [how, lose] of Object.entries(ways)) {
    const env = makeLobby();
    const [a] = twoCharacters(env);
    host(a);
    lose(env, a);
    const back = reconnected(env, a, { closed: false });
    const answer = finish(back, 20_000_000);
    expect(answer.reason === 'counted', `the 0.3.0 client after ${how}: ${answer.status}, ${answer.reason}`);
    same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [20_000_000, 0], `XP of each character after ${how}`);
  }
}

function theSeatFollowsTheLogin({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  host(a);
  player(env, { client: a.c, character: 'character-b' }); // another character, in the same seat
  env.advance(60_000);
  restart(env);
  finish(reconnected(env, a, { closed: false }), 7_000_000);
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [0, 7_000_000], 'XP after the change of the character');
}

function theSeatKeepsTheTimeOfTheLogin({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  host(a);
  env.advance(60_000);
  const run = runId(); // of character-a, refused so far
  player(env, { client: a.c, character: 'character-b' });
  restart(env);
  env.advance(5000);
  const answer = resend(reconnected(env, a, { closed: false }), 9_000_000, run, 1);
  expect(answer.reason === 'login_required', `a resend from before the change, after a restart: ${answer.status}, ${answer.reason}`);
}

// ---- the 0.3.0 client without a login and without a seat ----

function recentUseIsNoProof({ makeLobby }) {
  for (const days of [0, 6, 8, 400]) {
    const env = makeLobby();
    const [a] = twoCharacters(env);
    env.advance(days * DAY);
    const b = secondComputer(env, a, { character: 'character-b' }); // the only one used since
    const back = reconnected(env, a);
    const run = runId();
    const answer = finish(back, 20_000_000, run);
    expect(answer.reason === 'login_required', `a mission when the other character was last used ${days} days ago: ${answer.status}, ${answer.reason}`);
    same(ask(back, 'score.record', { board: 0, score: 900 }).reason, 'login_required', 'its score');
    same([stored(env), leagueXp(b)], [0, undefined], 'missions and league of the character used lately');
    same(levelUp(back, 77).code, 'link_lost', 'the answer that makes the game sign in again');
    player(env, { client: back.c, character: 'character-a' });
    env.advance(15_000);
    same(resend(back, 20_000_000, run, 1).reason, 'counted', 'the same mission sent again after that login');
    env.advance(7 * DAY); // another league round
    same(resend(back, 20_000_000, run, 1).reason, 'duplicate_submission', 'and once more in the next round');
    same([xpOf(env, 'character-a'), xpOf(env, 'character-b'), stored(env)], [20_000_000, 0, 1], 'XP of each character');
  }
}

function theOnlyCharacterUntilASecond({ makeLobby }) {
  const env = makeLobby();
  const a = player(env, { character: 'character-a' });
  const back = reconnected(env, a);
  same(finish(back, 1000).reason, 'counted', 'the only character of the account');
  secondComputer(env, a, { character: 'character-b' });
  const answer = finish(back, 5);
  expect(answer.reason === 'login_required', `after a second character signed in: ${answer.status}, ${answer.reason}`);
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [1000, 0], 'XP of each character');
}

function aClockThatStepsBack({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  env.clock.now -= 2000;
  const answer = finish(a, 3_000_000);
  expect(answer.reason === 'counted', `a first submission after the clock stepped back: ${answer.status}, ${answer.reason}`);
}

// ---- any order of messages, connections and restarts ----

// Two accounts with two computers and two characters each, one computer with the client of 0.3.0. Every stored mission has
// to be of the character that played it, once, with its first figures.
function session(makeLobby, seed) {
  const env = makeLobby();
  const pick = randomOf(seed);
  const computers = [];
  const missions = [];
  let refused = 0;
  const link = (pc) => {
    pc.p = secondComputer(env, pc.p);
    if (!pc.p.room) return;
    if (pc.p.c.call('room.resume', pc.p.room).code !== 'ok') pc.p.room = undefined;
  };
  const signIn = (pc) => { pc.p = { ...player(env, { client: pc.p.c, character: pc.character }), room: pc.p.room }; };
  for (let account = 0; account < 2; account++) {
    const first = player(env, { character: `${account}-a` });
    computers.push({ p: first, old: true, character: `${account}-a`, account }, { p: secondComputer(env, first, { character: `${account}-b` }), old: false, character: `${account}-b`, account });
  }
  const send = (pc, m) => {
    const data = [pc.p, m.xp, m.run, m.attempts];
    const answer = pc.old ? resend(...data) : named(pc.p, m.xp, { run: m.run, character: m.character, retry: m.attempts });
    m.attempts += 1;
    m.next = env.clock.now + 5000 + pick(8000);
    if (answer.status === 'ok') m.stored = true;
    else refused += 1;
    expect(answer.status === 'ok' || ['login_required', 'rate_limited'].includes(answer.reason), `seed ${seed}: ${show(answer)}`);
    m.settled = answer.status === 'ok' && pick(5) > 0; // the answer may be lost
    const row = env.host.sql.get('SELECT character, score FROM unx_runs WHERE run = ?', m.run);
    if (row) same([row.character, row.score], [m.character, m.xp], `seed ${seed}: a mission of ${m.character} given to`);
    same(Boolean(row), Boolean(m.stored), `seed ${seed}: a mission in the database`);
  };
  for (let step = 0; step < 260; step++) {
    env.advance(500 + pick(4000));
    for (const m of missions) if (!m.settled && m.attempts < 4 && m.next <= env.clock.now) send(m.pc, m);
    const pc = computers[pick(4)];
    switch (pick(12)) {
      case 0: pc.p.c.drop(); link(pc); break;
      case 1: { const before = pc.p.c; link(pc); if (pick(2)) before.drop(); break; }
      case 2: signIn(pc); break;
      case 3: pc.character = `${pc.account}-${pick(2) ? 'a' : 'b'}`; signIn(pc); break;
      case 4: if (!pc.p.room && pc.p.c.call('room.create', current.ROOM).code === 'ok') { const { room, member } = pc.p.c.conn.attachment(); pc.p.room = { room: String(room), member }; } break;
      case 5: if (pc.p.room) { pc.p.c.call('room.leave', { room: pc.p.room.room }); pc.p.room = undefined; } break;
      case 6: if (pick(3) === 0) { restart(env); computers.forEach(link); } break;
      case 7: if (missions.length) { const m = missions[pick(missions.length)]; if (m.stored) named(computers[pick(2) + 2 * m.pc.account].p, m.xp + pick(2), { run: m.run, character: `${m.pc.account}-b` }); } break;
      default: {
        const m = { run: runId(), xp: 1 + pick(200_000_000), character: pc.character, pc, attempts: 0 };
        missions.push(m);
        send(pc, m);
      }
    }
  }
  for (const character of ['0-a', '0-b', '1-a', '1-b']) {
    same(xpOf(env, character), missions.filter((m) => m.stored && m.character === character).reduce((sum, m) => sum + m.xp, 0), `seed ${seed}: XP of ${character}`);
  }
  return { missions: missions.length, refused, lost: missions.filter((m) => !m.stored).length };
}

function anyOrder({ makeLobby }) {
  let kept = 0;
  for (let seed = 1; seed <= 12; seed++) {
    const { missions, lost } = session(makeLobby, seed);
    kept += missions - lost;
  }
  expect(kept > 800, `only ${kept} missions were stored`);
}

// ---- a write that fails, wherever it does ----

function anyWriteMayFail({ makeLobby }) {
  const operations = {
    login: (env, a) => ask(a, 'login', { data: { character: { id: 'character-new', armor: 'x', level: 9, game_mode: 'normal' } }, client: { integrity: 0, country: 'br' } }).status === 'ok',
    mission: (env, a, run) => finish(a, 25_000_000, run).status === 'ok',
    'room.create': (env, a) => a.c.call('room.create', current.ROOM).code === 'ok',
    'room.resume': (env, a) => secondComputer(env, a).c.call('room.resume', a.room).code === 'ok',
  };
  for (const [name, work] of Object.entries(operations)) {
    let position = 0;
    for (let failed = true; failed; position++) {
      expect(position < 40, `${name} never succeeds`);
      const env = makeLobby({ log: () => {} });
      const [a] = twoCharacters(env);
      if (name === 'room.resume') host(a).c.drop();
      const run = runId();
      const { sql } = env.host;
      const original = sql.run;
      let left = position;
      failed = false;
      sql.run = (query, ...args) => {
        if (left-- === 0) {
          failed = true;
          throw new Error('disk full');
        }
        return original(query, ...args);
      };
      try { work(env, a, run); } catch { /* the caller got no answer */ }
      sql.run = original;
      const where = `${name}, write ${position + 1} failed`;
      const orphans = sql.get(`SELECT COUNT(*) AS n FROM unx_players p LEFT JOIN unx_characters c ON c.account = p.account AND c.character = p.character WHERE c.character IS NULL`).n;
      same(orphans, 0, `${where}: players whose character is not stored`);
      same(sql.get('SELECT COUNT(*) AS n FROM unx_runs r LEFT JOIN unx_league_members m ON m.account = r.account AND m.round = r.round WHERE m.account IS NULL').n, 0, `${where}: missions without their league`);
      if (failed && name !== 'room.create') expect(work(env, a, run), `${where}: the next attempt is refused`);
      if (name === 'mission') same([stored(env), xpOf(env, 'character-a'), leagueXp(a)], [1, 25_000_000, 25_000_000], `${where}: missions and XP`);
    }
    expect(position > 1, `${name} writes nothing`);
  }
}

// ---- invasions ----

const PUBLIC = 0x04000000;
const invadable = (level) => ({ world: 1, slots: 4, flags: PUBLIC, ints: [[0x4c, level], [0x4f, 0]], bin_ext: [[0x55, `0202${'00'.repeat(0x6e)}`]] });
function signedIn(env, character, { level = 30, mode = 'normal', integrity = 0, client } = {}) {
  const c = client ?? env.connect(`203.0.114.${(env.host.conns.size % 250) + 1}`);
  if (!client) c.hello({ name: `P${character}`, build: 'CUSA00062-1.06' });
  same(c.call('unx.request', { req: 'login', build: 'CUSA00062-1.06', data: { character: { id: character, armor: 'x', level, game_mode: mode } },
    client: { country: 'br', statistics: true, integrity } }).status, 'ok', `the login of ${character}`);
  return c;
}
// Another connection of the same account, which saw no login.
function nameless(env, c) {
  const second = env.connect('203.0.113.98');
  Object.assign(second, { account: c.account, secret: c.secret });
  second.hello({ name: 'Second', build: 'CUSA00062-1.06' });
  return second;
}
const otherComputer = (env, c, character, options) => signedIn(env, character, { client: nameless(env, c), ...options });

function theInvaderIsWhoPlays({ makeLobby }) {
  const env = makeLobby();
  const { room } = signedIn(env, 'the-host').call('room.create', invadable(30));
  const clean = signedIn(env, 'clean');
  const modified = otherComputer(env, clean, 'modified', { integrity: 2 });
  const answer = clean.call('room.join', { room: room.id, role: 'invader' });
  expect(answer.code === 'ok', `a verified invader while its other computer plays a modified character: ${answer.code}`);
  same(clean.call('room.leave', { room: room.id }).code, 'ok', 'leaving');
  signedIn(env, 'clean', { client: clean });
  same(modified.call('room.join', { room: room.id, role: 'invader' }).code, 'not_eligible', 'the modified character after the verified one signed in');
}

function theHostIsWhoPlays({ makeLobby }) {
  const env = makeLobby();
  const squad = signedIn(env, 'high', { level: 30 });
  const { room } = squad.call('room.create', invadable(30));
  otherComputer(env, squad, 'low', { level: 2 });
  const answer = signedIn(env, 'invader', { level: 31 }).call('room.join', { room: room.id, role: 'invader' });
  expect(answer.code === 'ok', `an invader one level above the host, whose other computer plays level 2: ${answer.code}`);
}

function theBattlesMapIsOfWhoLooks({ makeLobby }) {
  const env = makeLobby();
  const squad = signedIn(env, 'the-host');
  squad.call('room.create', { ...invadable(30), ints: [[0x4c, 30], [0x4d, 0], [0x4f, 0]] });
  same(squad.call('unx.request', { req: 'createOnlineMission', data: { base_type: 'mission', base_id: 7, metadata: {}, world_level: 0 } }).status, 'ok', 'the online mission');
  const viewer = signedIn(env, 'normal-viewer');
  otherComputer(env, viewer, 'hardcore-viewer', { mode: 'hardcore' });
  viewer.call('unx.request', { req: 'startViewingOnlineMissions', data: {} });
  const listed = viewer.events('unx.event').length;
  expect(listed === 1, `squads listed for a Normal character whose other computer plays Hardcore: ${listed}`);
}

const invade = (c, room) => c.call('room.join', { room: room.id, role: 'invader' }).code;

function anInvaderWithoutALogin({ makeLobby }) {
  const others = { verified: [{}, 'ok'], modified: [{ integrity: 2 }, 'not_eligible'], unknown: [{ integrity: 4 }, 'not_eligible'],
    'hardcore': [{ mode: 'hardcore' }, 'not_normal'], 'too strong': [{ level: 40 }, 'level_gap'] };
  for (const [name, [options, wanted]] of Object.entries(others)) {
    for (const last of [true, false]) {
      const env = makeLobby();
      const { room } = signedIn(env, 'the-host').call('room.create', invadable(30));
      const guest = signedIn(env, 'clean');
      otherComputer(env, guest, 'other', options);
      if (last) signedIn(env, 'clean', { client: guest });
      const back = nameless(env, guest);
      const code = invade(back, room);
      expect(code === wanted, `an invader who may be its ${name} character, last seen ${last ? 'before' : 'after'} the clean one: ${code}`);
      if (wanted === 'ok') continue;
      same(env.host.sql.get('SELECT COUNT(*) AS n FROM invasion_encounters').n, 0, 'encounters of a refused invasion');
      signedIn(env, 'clean', { client: back });
      same(invade(back, room), 'ok', `the clean character after its login (${name})`);
    }
  }
}

function aHostWithoutALogin({ makeLobby }) {
  for (const [low, wanted] of [[30, 'ok'], [2, 'host_unknown']]) {
    const env = makeLobby();
    const squad = signedIn(env, 'high', { level: 30 });
    otherComputer(env, squad, 'low', { level: low });
    const { room } = nameless(env, squad).call('room.create', invadable(30));
    const code = invade(signedIn(env, 'invader', { level: 31 }), room);
    expect(code === wanted, `the squad of a host of level 30 or ${low}: ${code}`);
  }
}

function aViewerWithoutALogin({ makeLobby }) {
  const env = makeLobby();
  const squad = signedIn(env, 'the-host');
  squad.call('room.create', { ...invadable(30), ints: [[0x4c, 30], [0x4d, 0], [0x4f, 0]] });
  squad.call('unx.request', { req: 'createOnlineMission', data: { base_type: 'mission', base_id: 7, metadata: {}, world_level: 0 } });
  const view = (c) => {
    const { code, status } = c.call('unx.request', { req: 'startViewingOnlineMissions', data: {} });
    return [status ?? code, c.events('unx.event').length];
  };
  const viewer = signedIn(env, 'normal-a');
  otherComputer(env, viewer, 'normal-b');
  const back = nameless(env, viewer);
  same(view(back), ['ok', 1], 'the map of an account that only plays Normal');
  otherComputer(env, back, 'z-hardcore', { mode: 'hardcore' });
  const again = nameless(env, back);
  same(view(again), ['link_lost', 0], 'the map of a player who may be Normal or Hardcore');
  signedIn(env, 'normal-a', { client: again });
  same(view(again), ['ok', 1], 'the map after the login');
}

function othersSeeWhoPlays({ makeLobby }) {
  const env = makeLobby();
  const squad = signedIn(env, 'played', { level: 30 });
  const id = env.host.sql.get('SELECT player_id FROM unx_players').player_id;
  const looker = signedIn(env, 'looker');
  const level = () => looker.call('unx.request', { req: 'getOtherPlayerData', data: { ids: [id] } }).result[0].character.level;
  squad.call('room.create', invadable(30));
  const other = otherComputer(env, squad, 'elsewhere', { level: 2 });
  expect(level() === 30, `the level of a player in a squad whose other computer signed in later: ${level()}`);
  squad.call('room.leave', { room: String(squad.conn.attachment().room) });
  same(level(), 2, 'the level of a player in no squad');
  signedIn(env, 'played', { client: squad });
  squad.call('room.create', invadable(30));
  other.hello({ name: 'Second' });
  same(other.call('room.create', invadable(2)).code, 'ok', 'a second squad of the account');
  same(level(), 30, 'the level of a player in two squads with two characters, as of the last login');
}

function anAnnouncedInvaderKeepsItsLogin({ makeLobby }) {
  for (const announced of [false, true]) {
    const env = makeLobby();
    const squad = signedIn(env, 'the-host');
    const { room } = squad.call('room.create', invadable(30));
    const guest = signedIn(env, 'guest-a');
    otherComputer(env, guest, 'guest-b');
    const { me } = guest.call('room.join', { room: room.id, role: 'invader' });
    if (announced) same(squad.call('room.set_external', { room: room.id, bin_ext: [[0x55, `0206${'00'.repeat(0x6e)}`]] }).code, 'ok', 'the announcement');
    guest.drop();
    const back = secondComputer(env, { c: guest });
    same(back.c.call('room.resume', { room: room.id, member: me }).code, 'ok', 'the seat retaken');
    const answer = finish(back, 6_000_000);
    expect(answer.reason === 'counted', `the XP of an ${announced ? 'announced' : 'admitted'} invader after a lost connection: ${answer.status}, ${answer.reason}`);
    same(xpOf(env, 'guest-a'), 6_000_000, 'XP of the invader');
  }
}

// The connection was lost before the answer to an invader join: the next one gives the seat up instead of retaking it.
function anAbandonedJoinHandsItsLoginOver({ makeLobby }) {
  for (const closed of [true, false]) {
    const env = makeLobby();
    const { room } = signedIn(env, 'the-host').call('room.create', invadable(30));
    const guest = signedIn(env, 'guest-a');
    otherComputer(env, guest, 'guest-b');
    same(guest.call('room.join', { room: room.id, role: 'invader' }).code, 'ok', 'the join');
    const { seq } = guest;
    if (closed) guest.drop();
    const back = secondComputer(env, { c: guest });
    back.c.call('room.leave', { room: room.id, abandoned: seq + 1 });
    same(finish(back, 1).reason, 'login_required', 'a connection that names another join');
    same(back.c.call('room.leave', { room: room.id, abandoned: seq }).code, 'ok', 'the seat given up');
    same(env.host.sql.get('SELECT COUNT(*) AS n FROM members').n, 1, 'seats left');
    const answer = finish(back, 6_000_000);
    expect(answer.reason === 'counted', `the XP after an abandoned join: ${answer.status}, ${answer.reason}`);
    same([xpOf(env, 'guest-a'), xpOf(env, 'guest-b')], [6_000_000, 0], 'XP of each character');
  }
}

// ---- what can be seen of a refusal ----

function refusalsAreExplained({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  const back = reconnected(env, a);
  const score = ask(back, 'score.record', { board: 0, score: 900 });
  same([score.status, score.reason], ['bad_req', 'login_required'], 'a score of a connection without a login');
  expect(score.note.startsWith('not counted: ') && !score.note.includes('character-a'), `its note: ${score.note}`);
  same(ask(back, 'score.record', { board: 0, score: 900, character: 'nobody' }).reason, 'unknown_character', 'a score of an unknown character');
  finish(back, 5);
  named(back, 5, { character: 'nobody' });
  finish(back, -1);
  same([counter(env, 'stats_unattributed'), counter(env, 'stats_rejected')], [2, 3], 'missions without a known character, of all refused ones');
}

function otherFiguresAreSeen({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const run = runId();
  finish(p, 100, run);
  finish(p, 100, run);
  finish(p, 200, run);
  same([counter(env, 'stats_accepted'), counter(env, 'stats_duplicate'), counter(env, 'stats_mismatch')], [1, 1, 1], 'missions counted, sent again, sent again with other figures');
  same(xpOf(env, p.character), 100, 'XP');
}

// ---- score boards ----

function aModifiedBestHoldsNoPlace({ makeLobby }) {
  const env = makeLobby();
  const p = player(env, { character: 'cheated-later' });
  const rival = player(env);
  ask(rival, 'score.record', { board: 0, score: 100 });
  ask(p, 'score.record', { board: 0, score: 900 });
  const q = player(env, { client: p.c, character: 'clean' });
  same(ask(q, 'score.record', { board: 0, score: 500 }).result.recorded, false, 'a lower score while the best one stands');
  player(env, { client: p.c, character: 'cheated-later', integrity: 1 });
  player(env, { client: p.c, character: 'clean' });
  env.advance(4000);
  const answer = ask(q, 'score.record', { board: 0, score: 500 }).result;
  expect(answer.recorded && answer.rank === 1, `the best score of the clean character: ${show(answer)}`);
  same(ask(rival, 'score.range', { board: 0, start: 0, count: 10 }).result.entries.map((e) => [e.rank, e.score]), [[1, 500], [2, 100]], 'the board');
  same(env.host.sql.get('SELECT character FROM unx_scores WHERE score = 500').character, 'clean', 'the character of the entry');
}

// An account has one score per board: one that is not shown neither blocks nor replaces one that is.
function anUnverifiedBestHoldsNoPlace({ makeLobby }) {
  for (const verifiedFirst of [false, true]) {
    const env = makeLobby();
    const p = player(env, { character: 'verified' });
    const record = (character, integrity, score) => {
      player(env, { client: p.c, character, integrity });
      env.advance(4000);
      const { recorded, rank } = ask(p, 'score.record', { board: 0, score }).result;
      return [recorded, rank];
    };
    const verified = () => record('verified', 0, 500);
    const unverified = () => record('unverified', -1, 900);
    const answers = verifiedFirst ? [verified(), unverified()] : [unverified(), verified()];
    same(answers, verifiedFirst ? [[true, 1], [false, 1]] : [[true, 0], [true, 1]], `the answers, the verified one ${verifiedFirst ? 'first' : 'last'}`);
    env.advance(4000);
    same(ask(player(env), 'score.range', { board: 0, start: 0, count: 10 }).result.entries.map((e) => e.score), [500], 'the board');
    same([record('verified', 0, 400), record('verified', 0, 600)], [[false, 1], [true, 1]], 'a lower and a higher one of the verified character');
  }
}

// ---- the country totals of a server that counts unverified characters ----

const rankingPolicy = resolvePolicy({ includeUnverified: true });
// The login of an updated computer whose record has a mark of version 0.3.0.
function markedLogin(p, mark = 'legacy') {
  p.env.advance(1000);
  const answer = ask(p, 'login', { build: 'CUSA00062-1.06', data: { character: { id: p.character, armor: 'health_regen', level: 30, paragon_level: 95, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, integrity: 1, integrity_rule: 2, mark } });
  same(answer.status, 'ok', `a login with the mark ${mark}`);
  p.env.advance(1000);
  return answer.recovery?.state;
}
const totals = (p) => ask(p, 'countryStatsReport').result.current_stats.stats.map((r) => [r.country, r.score_low_bits]);

function whoCountsWithTheUnverified({ makeLobby }) {
  const env = makeLobby({ rankingPolicy });
  const [sure, unsure, other] = [player(env, { character: 'sure' }), player(env, { character: 'unsure', integrity: -1 }), player(env, { character: 'other', integrity: -1, country: 'jp' })];
  const cold = () => {
    env.host.conns.clear();
    env.lobby = new env.lobby.constructor(env.host, { rankingPolicy });
    return totals(secondComputer(env, sure));
  };
  const both = (wanted, what) => { same(totals(sure), wanted, what); same(cold(), wanted, `${what}, after a restart`); };
  same(totals(sure), [], 'the totals before any mission');
  finish(sure, 3000);
  finish(unsure, 9000);
  finish(other, 700);
  same(totals(sure), [['br', 6000], ['jp', 700]], 'the totals with unverified characters');
  const late = runId();
  const began = env.clock.now;
  same(markedLogin(unsure), 'recovered', 'the login of the marked character');
  same(totals(sure), [['br', 3000], ['jp', 700]], 'the totals right after a recovery hid earlier missions');
  same(totals(other), totals(sure), 'the totals another player sees');
  const run = runId();
  same(named(unsure, 5000, { run }).reason, 'counted', 'a mission after the recovery');
  same(totals(sure), [['br', 4000], ['jp', 700]], 'the totals with a mission after the recovery');
  env.advance(15_000);
  same(named(unsure, 5000, { run, retry: 1 }).reason, 'duplicate_submission', 'the same mission again');
  named(unsure, 80_000, { run: late, began });
  same(totals(sure), [['br', 4000], ['jp', 700]], 'the totals after a resend and a mission from before the recovery');
  sure.c.call('profile.set', { country: 'de' });
  finish(sure, 100);
  same(totals(unsure), [['br', 4000], ['de', 100], ['jp', 700]], 'the totals after a player chose another country');
  player(env, { client: other.c, character: 'other', integrity: 1 });
  same(totals(unsure), [['br', 4000], ['de', 100]], 'the totals after a character was marked as modified');
  const [again] = [secondComputer(env, unsure)];
  same(markedLogin({ ...again, character: 'unsure' }, 'cheat'), 'marked', 'a cheat after the recovery');
  both([['br', 3000], ['de', 100]], 'the totals after a cheat of the recovered character');
}

// How many reports read the totals again.
function anOrdinaryLoginKeepsTheTotals({ makeLobby }) {
  const env = makeLobby({ rankingPolicy });
  const [a, b] = [player(env, { character: 'a' }), player(env, { character: 'b', integrity: -1 })];
  finish(a, 1000);
  finish(b, 3000);
  totals(a);
  const { sql } = env.host;
  const all = sql.all;
  let read = 0;
  sql.all = (query, ...args) => { read += /FROM unx_country_players t/.test(query); return all(query, ...args); };
  try {
    for (let i = 0; i < 5; i++) { player(env, { client: a.c, character: 'a' }); player(env, { client: b.c, character: 'b', integrity: -1 }); totals(a); }
    same(read, 0, 'readings of the totals after logins that change nothing');
    markedLogin(b);
    totals(a);
    totals(b);
    same(read, 1, 'readings of the totals after a recovery');
  } finally { sql.all = all; }
}

// A login that verifies a character with missions also makes its league membership.
function aVerifyingLoginMayFail({ makeLobby }) {
  let position = 0;
  for (let failed = true; failed; position++) {
    expect(position < 40, 'the login never succeeds');
    const env = makeLobby({ log: () => {} });
    const p = player(env, { character: 'hero', integrity: -1 });
    finish(p, 1000);
    const { sql } = env.host;
    const run = sql.run;
    let left = position;
    failed = false;
    sql.run = (query, ...args) => {
      if (left-- === 0) { failed = true; throw new Error('disk full'); }
      return run(query, ...args);
    };
    try { player(env, { client: p.c, character: 'hero' }); } catch { /* no answer */ }
    sql.run = run;
    same(sql.get(`SELECT COUNT(*) AS n FROM unx_league_groups g LEFT JOIN unx_league_members m ON m.group_id = g.id WHERE m.account IS NULL`).n, 0,
      `write ${position + 1} of the login failed: groups without a member`);
    if (failed) player(env, { client: p.c, character: 'hero' });
    same(leagueXp(p), 1000, `write ${position + 1} failed: league XP after the next login`);
  }
  expect(position > 3, 'the login makes no membership');
}

function ranksOfAPage({ makeLobby }) {
  const env = makeLobby();
  const scores = [900, 900, 800, 700, 700, 700, 600, 500, 500, 400, 300];
  const players = scores.map((score) => {
    const p = player(env);
    env.advance(1000);
    same(ask(p, 'score.record', { board: 0, score }).status, 'ok', 'a score');
    return p;
  });
  players.slice(0, 7).forEach((p) => p !== players[6] && env.host.sql.run('INSERT INTO friends VALUES (?, ?, 0)', players[6].c.account, p.c.account));
  for (const friends of [false, true]) {
    const all = friends ? scores.slice(0, 7) : scores;
    for (let start = 0; start < all.length + 1; start++) {
      for (const count of [1, 3, SCORE_LIMITS.page]) {
        env.advance(4000);
        const { entries, total } = ask(players[6], 'score.range', { board: 0, start, count, friends }).result;
        same(total, all.length, 'entries of the board');
        same(entries.map((e) => [e.index, e.score, e.rank]), all.slice(start, start + count).map((s, i) => [start + i, s, 1 + all.filter((o) => o > s).length]),
          `index, score and rank of a page of ${count} from ${start}`);
      }
    }
  }
}

const PROPERTIES = {
  theSeatRemembersItsLogin: ['a seat keeps the login of its connection over an eviction and a deploy', theSeatRemembersItsLogin],
  theSeatFollowsTheLogin: ['a change of the character in a seat is kept with the seat', theSeatFollowsTheLogin],
  theSeatKeepsTheTimeOfTheLogin: ['a retaken seat gives no older mission to the character it changed to', theSeatKeepsTheTimeOfTheLogin],
  recentUseIsNoProof: ['how lately a character was used gives it no mission of a connection without a login', recentUseIsNoProof],
  theOnlyCharacterUntilASecond: ['the only character of an account needs no login, until there is a second one', theOnlyCharacterUntilASecond],
  aClockThatStepsBack: ['a clock that steps back refuses no first submission', aClockThatStepsBack],
  anyOrder: ['in any order of messages, connections and restarts a mission is its own character\'s, once', anyOrder],
  anyWriteMayFail: ['whichever write fails, nothing is half stored and the next attempt succeeds', anyWriteMayFail],
  theInvaderIsWhoPlays: ['an invader is judged by the character of its own connection', theInvaderIsWhoPlays],
  theHostIsWhoPlays: ['an invasion is judged by the character the host plays', theHostIsWhoPlays],
  theBattlesMapIsOfWhoLooks: ['the Battles map lists squads for the character that looks', theBattlesMapIsOfWhoLooks],
  anInvaderWithoutALogin: ['an invader without a login is admitted only if each of its characters would be', anInvaderWithoutALogin],
  aHostWithoutALogin: ['the level of a host without a login counts only if each of its characters agrees', aHostWithoutALogin],
  aViewerWithoutALogin: ['a viewer who may play either mode is asked to sign in, not shown a guess', aViewerWithoutALogin],
  othersSeeWhoPlays: ['others see the character a player has in its squad', othersSeeWhoPlays],
  aModifiedBestHoldsNoPlace: ['the score of a character modified since holds no place for the others of its account', aModifiedBestHoldsNoPlace],
  whoCountsWithTheUnverified: ['the country totals of a server that counts unverified characters follow a recovery', whoCountsWithTheUnverified],
  anOrdinaryLoginKeepsTheTotals: ['a login that changes nothing leaves the country totals in memory', anOrdinaryLoginKeepsTheTotals],
  aVerifyingLoginMayFail: ['a login that fails while it joins a league leaves no empty group', aVerifyingLoginMayFail],
  anUnverifiedBestHoldsNoPlace: ['the score of an unverified character neither blocks nor replaces a verified one', anUnverifiedBestHoldsNoPlace],
  anAnnouncedInvaderKeepsItsLogin: ['an invader keeps its login in its seat, announced or not', anAnnouncedInvaderKeepsItsLogin],
  anAbandonedJoinHandsItsLoginOver: ['a connection that gives up the join of the lost one keeps its login', anAbandonedJoinHandsItsLoginOver],
  refusalsAreExplained: ['a refusal for want of a character says so, to the client and in the totals', refusalsAreExplained],
  otherFiguresAreSeen: ['a mission sent again with other figures is seen in the totals', otherFiguresAreSeen],
  ranksOfAPage: ['every page of a score board has the ranks of the whole board', ranksOfAPage],
};
proveProperties(PROPERTIES);

test('the totals the /admin page shows are all the Worker keeps', async () => {
  const { ADMIN_JS } = await import('../src/admin_page.js');
  for (const name of ['stats_mismatch', 'stats_unattributed']) expect(COUNTERS.includes(name) && ADMIN_JS.includes(`pair('${name}')`), `${name} is not shown`);
});

test('the Durable Object: a login outlives a hibernation in its socket and a deploy in its seat, and both stay small', async () => {
  const state = new DurableObjectState();
  let object = await state.wake();
  let seq = 0;
  const call = (ws, op, body = {}) => {
    state.deliver(object, ws, JSON.stringify({ op, seq: ++seq, ...body }));
    return ws.sent.filter((m) => typeof m === 'string').map((m) => JSON.parse(m)).find((m) => m.re === seq);
  };
  const greet = async () => {
    const ws = await state.connect(object, '203.0.113.7');
    same(call(ws, 'hello', { proto: 1, game: 'Alienation', build: 'CUSA00062-1.06', account: '18446744073709551615', secret: 'cd'.repeat(32), name: 'W'.repeat(64),
      version: 'v'.repeat(64), platform: 'windows', relay: true, lobby: true, online_protocol: 65535 }).code, 'ok', 'hello');
    return ws;
  };
  const login = (ws, id) => call(ws, 'unx.request', { req: 'login', data: { character: { id, armor: 'x', level: 30, game_mode: 'normal' } }, client: { integrity: 0, country: 'br' } });
  const mission = (ws, score) => call(ws, 'unx.request', { req: 'submitMissionEndStats', run: runId(), data: { score, aliens_killed: 4 } });
  const other = await greet();
  login(other, 'x'.repeat(96));
  const ws = await greet();
  login(ws, 'y'.repeat(96));
  const { room, me } = call(ws, 'room.create', current.ROOM);
  same(call(ws, 'udp', { port: 65535, lan: Array.from({ length: LIMITS.lanCandidates }, (_, i) => ({ ip: `192.168.100.${100 + i}`, port: 65535 })) }).code, 'ok', 'udp');
  same(call(ws, 'presence.set', { data: 'ab'.repeat(LIMITS.presenceDataBytes), status: 'cd'.repeat(LIMITS.presenceStatusBytes) }).code, 'ok', 'presence');
  assert.ok(ws.stored.hero && ws.stored.udp && ws.stored.pstatus && ws.stored.lobby, 'the attachment has every part');
  const bytes = serialize(ws.stored).length;
  expect(bytes < 2048, `a socket attachment of ${bytes} bytes`);
  object = await state.wake(); // the sockets hibernated
  same(mission(ws, 5).reason, 'counted', 'a mission on the socket that woke the object');
  state.sockets = [];
  object = await state.wake(); // a deploy: every socket is gone, without a close event
  const back = await greet();
  same(call(back, 'room.resume', { room: room.id, member: me }).code, 'ok', 'the seat retaken');
  same(mission(back, 7).reason, 'counted', 'a mission after the deploy');
  same(state.store.all('SELECT DISTINCT character FROM unx_runs').map((r) => r.character), ['y'.repeat(96)], 'the character of both missions');
});

const MUTANTS = [
  { id: 'login-lost-with-the-object', property: 'theSeatRemembersItsLogin', symptom: 'after a deploy that told nobody: bad_req, login_required', file: 'lobby.js',
    edits: [['this.holdSeat(m, seatLogin(m), until)', `this.holdSeat(m, ${REACHED} ? undefined : seatLogin(m), until)`]] },
  { id: 'login-lost-with-the-connection', property: 'theSeatRemembersItsLogin', symptom: 'after an eviction after the connection closed: bad_req, login_required', file: 'lobby.js',
    edits: [['this.holdSeat(member, att.hero,', `this.holdSeat(member, ${REACHED} ? undefined : att.hero,`]] },
  { id: 'seat-never-resumes-the-login', property: 'theSeatRemembersItsLogin', symptom: 'bad_req, login_required', file: 'lobby.js',
    edits: [['att.hero ??= seatLogin(member);', `${REACHED};`]] },
  { id: 'seat-keeps-the-first-login', property: 'theSeatFollowsTheLogin', symptom: 'XP after the change of the character: [7000000,0]', file: 'lobby.js',
    edits: [['      this.keepLogin(att);\n', `      ${REACHED};\n`]] },
  { id: 'seat-forgets-the-time', property: 'theSeatKeepsTheTimeOfTheLogin', symptom: 'after a restart: ok, counted', file: 'lobby.js',
    edits: [['{ login: { ...hero, held } }', `{ login: { ...hero, since: ${REACHED} && 0, held } }`]] },
  { id: 'recent-character-plays', property: 'recentUseIsNoProof', symptom: 'last used 8 days ago: ok, counted',
    edits: [['return known.length === 1 ? known[0] : null;', `const fresh = this.sql.all(\`\${columns} AND character IN (SELECT character FROM unx_characters WHERE last_seen > ?)\`, att.account, this.now() - (${REACHED} && 604_800_000));\n    return known.length === 1 ? known[0] : fresh.length === 1 ? fresh[0] : null;`]] },
  { id: 'first-character-plays', property: 'theOnlyCharacterUntilASecond', symptom: 'after a second character signed in: ok, counted',
    edits: [['return known.length === 1 ? known[0] : null;', `return ${REACHED} && known[0];`]] },
  { id: 'last-login-invades', property: 'anInvaderWithoutALogin', symptom: 'an invader who may be its modified character, last seen before the clean one: ok', file: 'invasion.js',
    edits: [[': sql.all(columns, account);', `: sql.all(\`\${columns} ORDER BY c.last_seen DESC, c.rowid LIMIT 1\`, ${REACHED} && account);`]] },
  { id: 'one-clean-character-is-enough', property: 'anInvaderWithoutALogin', symptom: 'an invader who may be its modified character', file: 'invasion.js',
    edits: [['!characters.every((c) => competitive(c.integrity))', `!(${REACHED} && characters.some((c) => competitive(c.integrity)))`]] },
  { id: 'one-normal-character-is-enough', property: 'anInvaderWithoutALogin', symptom: 'an invader who may be its hardcore character', file: 'invasion.js',
    edits: [["characters.some((c) => c.mode !== 'normal')", `${REACHED} && characters.every((c) => c.mode !== 'normal')`]] },
  { id: 'any-host-will-do', property: 'aHostWithoutALogin', symptom: 'a host of level 30 or 2: ok', file: 'invasion.js',
    edits: [["if (gaps.size !== 1) return 'host_unknown';\n    if (gaps.has(true))", `if (gaps.size === 0) return 'host_unknown';\n    if (${REACHED} && !gaps.has(false))`]] },
  { id: 'map-of-the-first-mode', property: 'aViewerWithoutALogin', symptom: 'who may be Normal or Hardcore: ["ok",1]', file: 'online_missions.js',
    edits: [['if (this.modes(att).size > 1) return SIGN_IN_AGAIN;', `${REACHED};`], ['if (!mode || other) return [];', 'if (!mode) return [];']] },
  { id: 'others-see-the-last-login', property: 'othersSeeWhoPlays', symptom: 'whose other computer signed in later: 2', file: 'unx.js',
    edits: [['if (seat) Object.assign(', `if (seat && !${REACHED}) Object.assign(`]] },
  { id: 'modified-best-stays', property: 'aModifiedBestHoldsNoPlace', symptom: 'the best score of the clean character: {"recorded":false', edits: [['      msg.board, att.account, MODIFIED_MARKS);', `      msg.board, att.account, ${REACHED} && 0);`]] },
  { id: 'recovery-unseen-by-the-totals', property: 'whoCountsWithTheUnverified', symptom: 'right after a recovery hid earlier missions: [["br",6000]', file: 'unx.js',
    edits: [['if (ruling.hides || (before', `if ((ruling.hides && !${REACHED}) || (before`]] },
  { id: 'every-login-forgets-the-totals', property: 'anOrdinaryLoginKeepsTheTotals', symptom: 'after logins that change nothing: 5, not 0', file: 'unx.js',
    edits: [['if (ruling.hides || (before', `if (${REACHED} || (before`]] },
  { id: 'half-a-league-joined', property: 'aVerifyingLoginMayFail', symptom: 'groups without a member: 1, not 0',
    edits: [['this.sql.transaction(() => { joined = this.enroll(account, now); });', `if (${REACHED}) joined = this.enroll(account, now);`]] },
  { id: 'unverified-best-blocks', property: 'anUnverifiedBestHoldsNoPlace', symptom: 'the answers, the verified one last',
    edits: [['(shown === seen ? best.score >= msg.score : seen)', `(shown === seen || ${REACHED} ? best.score >= msg.score : seen)`]] },
  { id: 'unverified-replaces-the-verified', property: 'anUnverifiedBestHoldsNoPlace', symptom: 'the answers, the verified one first',
    edits: [['(shown === seen ? best.score >= msg.score : seen)', `(shown === seen ? best.score >= msg.score : !${REACHED} && seen)`]] },
  { id: 'clock-refuses-a-mission', property: 'aClockThatStepsBack', symptom: 'after the clock stepped back: bad_req, login_required',
    edits: [['return attempts > 0 && this.now()', `return ${REACHED} && this.now()`]] },
  { id: 'any-order-last-character', property: 'anyOrder', symptom: 'given to',
    edits: [['return known.length === 1 ? known[0] : null;', `return ${REACHED} && this.sql.get(\`\${columns} ORDER BY (SELECT u.last_seen FROM unx_characters u WHERE u.rowid = row) DESC\`, att.account);`]] },
  { id: 'any-order-resend-follows', property: 'anyOrder', symptom: 'given to',
    edits: [['return attempts > 0 && this.now()', `return !${REACHED} && attempts > 0 && this.now()`]] },
  { id: 'any-order-stale-seat', property: 'anyOrder', symptom: 'given to', file: 'lobby.js',
    edits: [['      this.keepLogin(att);\n', `      ${REACHED};\n`], ['heldBy(member, hero, until), member.room', 'heldBy(member, seatLogin(member) ?? hero, until), member.room'],
      ['JSON.stringify(udp.lan), heldBy(member, att.hero, att.cid)', 'JSON.stringify(udp.lan), heldBy(member, seatLogin(member) ?? att.hero, att.cid)']] },
  { id: 'login-half-stored', property: 'anyWriteMayFail', symptom: 'login, write 2 failed: players whose character is not stored: 1', file: 'unx.js',
    edits: [['    this.sql.transaction(() => {\n      let known', `    ((work) => ${REACHED} && work())(() => {\n      let known`]] },
  { id: 'mission-half-stored', property: 'anyWriteMayFail', symptom: 'missions without their league: 1',
    edits: [["    this.sql.transaction(() => {\n      stored =", `    ((work) => ${REACHED} && work())(() => {\n      stored =`]] },
  { id: 'account-invades', property: 'theInvaderIsWhoPlays', symptom: 'plays a modified character: not_eligible', file: 'lobby.js',
    edits: [['charactersOf(this.host.sql, att.account, att.hero)', `charactersOf(this.host.sql, att.account, ${REACHED} ? undefined : att.hero)`]] },
  { id: 'account-hosts', property: 'theHostIsWhoPlays', symptom: 'plays level 2: host_unknown', file: 'lobby.js',
    edits: [['charactersOf(this.host.sql, owner.account, seatLogin(owner))', `charactersOf(this.host.sql, owner.account, ${REACHED} ? undefined : seatLogin(owner))`]] },
  { id: 'account-looks', property: 'theBattlesMapIsOfWhoLooks', symptom: 'plays Hardcore: 0', file: 'online_missions.js',
    edits: [['charactersOf(this.sql, att.account, att.hero)', `charactersOf(this.sql, att.account, ${REACHED} ? undefined : att.hero)`]] },
  { id: 'admission-drops-the-login', property: 'anAnnouncedInvaderKeepsItsLogin', symptom: 'the XP of an admitted invader after a lost connection: bad_req', file: 'lobby.js',
    edits: [['written, ...withLogin(att.hero, att.cid) }', `written, ...(${REACHED} && {}) }`], ['this.holdSeat(member, att.hero,', 'this.holdSeat(member, seatLogin(member),']] },
  { id: 'announcement-drops-the-login', property: 'anAnnouncedInvaderKeepsItsLogin', symptom: 'the XP of an announced invader after a lost connection: bad_req', file: 'lobby.js',
    edits: [['{ seq: admission.seq, login: admission.login }', `{ seq: ${REACHED} && admission.seq }`], ['this.holdSeat(member, att.hero,', 'this.holdSeat(member, seatLogin(member),']] },
  { id: 'abandoned-join-drops-the-login', property: 'anAbandonedJoinHandsItsLoginOver', symptom: 'the XP after an abandoned join: bad_req, login_required', file: 'lobby.js',
    edits: [['att.hero ??= seatLogin(seat);', `${REACHED};`]] },
  { id: 'score-refused-in-silence', property: 'refusalsAreExplained', symptom: 'a score of a connection without a login: ["bad_req",null]',
    edits: [['...(!profile && this.nobody(att, msg))', `...(!profile && !${REACHED} && this.nobody(att, msg))`]] },
  { id: 'unattributed-not-counted', property: 'refusalsAreExplained', symptom: 'of all refused ones: [0,3]',
    edits: [["if (why.reason === 'login_required' ||", `if (${REACHED} && why.reason === 'none' ||`], ["why.reason === 'unknown_character') this", 'false) this']] },
  { id: 'mismatch-called-a-resend', property: 'otherFiguresAreSeen', symptom: '[1,2,0]',
    edits: [["this.count(differs ? 'stats_mismatch'", `this.count(differs && !${REACHED} ? 'stats_mismatch'`]] },
  { id: 'ties-get-other-ranks', property: 'ranksOfAPage', symptom: 'index, score and rank of a page of 3 from 0',
    edits: [['if (i && r.score !== rows[i - 1].score) rank', `if (i && ${REACHED}) rank`]] },
  { id: 'page-starts-at-its-index', property: 'ranksOfAPage', symptom: 'index, score and rank of a page of 1 from 1',
    edits: [['    let rank = 1;\n', `    let rank = ${REACHED} && 1 + msg.start;\n`], ['if (rows.length && msg.start) {', 'if (false) {']] },
];
proveMutants(fixture, PROPERTIES, MUTANTS);
