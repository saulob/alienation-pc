// The one recovery of characters that version 0.3.0 marked without a cheat (src/recovery.js): who gets it, that nobody gets
// it twice, that nothing from before it counts, and what the Workers from before it make of the same database. With
// counter-proofs.
//   node --no-warnings --test-reporter=spec test/integrity_amnesty.test.js
import { mkdirSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import { releasedWorker } from './support/released_worker.js';
import { ask, host, league, leagueXp, members, moreMissions, named, randomOf, resend, runId, sameSchema, schemas, secondComputer, startOf, statements, submit } from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const NOW = Date.parse('2026-12-30T12:00:00Z');
const MOST = 2_147_483_647;
const FIXED = '85a332c'; // no undue marks any more, and no recovery yet
const BUILDS = ['CUSA00062-1.00', 'CUSA00062-1.06', 'CUSA04430-1.00'];
const fixture = openFixture('alienation-amnesty');
const workerOf = async (name, commit) => {
  const folder = join(fixture.path, name);
  mkdirSync(folder);
  return (await releasedWorker(folder, commit)).Lobby;
};
const ReleasedLobby = await workerOf('released');
const FixedLobby = await workerOf('fixed', FIXED);

let made = 0;
const idOf = (day = '2026-12-20', name = 'Player') => `${++made}-${day}T10:00:00.00Z-${name}`;
const world = ({ makeLobby }, options = {}) => makeLobby({ now: NOW, ...options });

// A new connection, of `computer`'s account or a new one.
function connection(env, build, computer) {
  made += 1;
  const c = env.connect(`198.51.${Math.floor(made / 200) % 200}.${(made % 200) + 1}`);
  if (computer) Object.assign(c, { account: computer.c.account, secret: computer.c.secret });
  c.hello({ name: `Synthetic${c.account}`, build });
  return c;
}

// A login as the game sends it. rule 2: a client of now, which says what its mark is; rule 0: one of version 0.3.0.
// `on`: the connection of that player; `computer`: another connection of that player's account.
function enter(env, { on, computer, character = on?.character ?? computer?.character ?? idOf(), integrity = 1, rule = 2, mark = integrity > 0 && integrity & 1 ? 'legacy' : '',
  country = 'br', statistics = true, armor = 'health_regen', level = 30, build = BUILDS[1] } = {}) {
  const c = on?.c ?? connection(env, build, computer);
  const client = { country, statistics, integrity, ...(rule && { integrity_rule: rule, ...(mark && { mark }) }) };
  const login = c.call('unx.request', { req: 'login', data: { character: { id: character, armor, level, paragon_level: 95, game_mode: 'normal' } }, client, build });
  expect(login.status === 'ok', `login refused: ${show(login)}`);
  return { c, env, character, rule, id: login.result.id, recovery: login.recovery, note: login.note, time: login.time };
}
const released = (options) => enter(options.env, { rule: 0, ...options });
// A character the Worker had verified before version 0.3.0 marked it, with a mission; and one marked on its computer only.
function marked(options) {
  const p = released({ ...options, integrity: 0 });
  named(p, 50);
  return released({ env: options.env, on: p, build: options.build });
}
const recovered = (env, options = {}) => enter(env, { on: released({ env, build: options.build, integrity: 0 }), ...options });

const rowOf = (env, p) => env.host.sql.get(`SELECT c.integrity AS stored, COALESCE(x.integrity, c.integrity) AS counts, x.granted, x.runs_after FROM unx_characters c
  LEFT JOIN unx_recoveries x ON x.account = c.account AND x.character = c.character WHERE c.account = ? AND c.character = ?`, p.c.account, p.character);
const counts = (env, p) => rowOf(env, p).counts;
const store = (env, p, integrity) => env.host.sql.run('UPDATE unx_characters SET integrity = ? WHERE account = ? AND character = ?', integrity, p.c.account, p.character);
const scored = (p, score, id = 3, more = {}) => ask(p, 'score.record', { board: id, score, character: p.character, ...startOf(p, more) }).result;
const reasonOf = (p, xp = 100, more = {}) => named(p, xp, more).reason;
const figures = (p) => Object.fromEntries(ask(p, 'countryStatsReport').result.current_stats.stats.map((r) => [r.country,
  [r.score_high_bits * 2 ** 32 + r.score_low_bits, r.total_aliens_killed_high_bits * 2 ** 32 + r.total_aliens_killed_low_bits]]));
const board = (p, id = 3) => ask(p, 'score.range', { board: id, start: 0, count: 30 }).result.entries.map((e) => e.score);
const counter = (env, name) => env.host.sql.get('SELECT TOTAL(count) AS n FROM unx_counters WHERE name = ?', name).n;
function restart(env, Worker = env.lobby.constructor) {
  env.host.conns.clear();
  env.lobby = new Worker(env.host, {});
}
const SQUAD = { ...current.ROOM, flags: 0x04000000, ints: [[0x4c, 3], [0x4d, 0], [0x4f, 2]], bin_ext: [[0x55, `0202${'00'.repeat(0x6e)}`]] };
function invades(env, p, build = BUILDS[1]) {
  const squad = enter(env, { integrity: 0, build });
  const { room } = squad.c.call('room.create', SQUAD);
  const { code } = p.c.call('room.join', { room: room.id, role: 'invader' });
  if (code === 'ok') p.c.call('room.leave', { room: room.id });
  squad.c.drop();
  return code;
}

// ---- who is recovered, and as what ----

// What counts after the recovery of a character stored with each combination of flags; 8 stands for a flag of a later
// version. new, old: made since version 0.3.0 or before; played: with a mission from when it was verified.
const AFTER = {
  1: { new: 4, old: 4, played: 0 }, 3: { new: 6, old: 6, played: 2 }, 5: { new: 4, old: 4, played: 4 },
  7: { new: 6, old: 6, played: 6 }, 9: { new: 12, old: 12, played: 8 }, 13: { new: 12, old: 12, played: 12 },
};
const SAID = { 'an old mark': [1, 'legacy'], 'nothing of it': [-1, ''], 'it is clean': [0, ''] };

function everyState(harness) {
  const env = world(harness);
  const verdict = (flags) => (flags & ~4 ? 'character_modified' : flags ? 'character_not_verified' : 'counted');
  for (const [stored, wanted] of Object.entries(AFTER)) {
    for (const [kind, flags] of Object.entries(wanted)) {
      for (const [what, [integrity, mark]] of Object.entries(SAID)) {
        const character = idOf(kind === 'new' ? '2026-12-20' : '2026-05-01');
        const p = released({ env, character, integrity: 0 });
        if (kind === 'played') named(p, 1000);
        store(env, p, Number(stored));
        const q = enter(env, { on: p, integrity, mark });
        const where = `flags ${stored}, ${kind}, a computer that says ${what}`;
        same([counts(env, p), q.recovery], [flags, { state: 'recovered', verified: flags === 0 }], where);
        same(reasonOf(q), verdict(flags), `${where}: a mission`);
        q.c.drop();
      }
    }
  }
  for (const stored of [0, 2, 4, 6, 8]) {
    const p = released({ env, integrity: 0 });
    store(env, p, stored);
    for (const integrity of [-1, 0]) same(enter(env, { on: p, integrity }).recovery, undefined, `flags ${stored}, no mark anywhere: a recovery`);
    same([counts(env, p), rowOf(env, p).granted], [stored & 2 ? 6 : stored & ~4, null], `flags ${stored} without a mark`);
    p.c.drop();
  }
  for (const [stored, flags] of [[0, 0], [2, 2], [4, 4], [6, 6], [8, 8]]) {
    const p = released({ env, integrity: 0 });
    store(env, p, stored);
    enter(env, { on: p });
    same(counts(env, p), flags, `flags ${stored}, the mark only on the computer`);
    p.c.drop();
  }
  const seen = [idOf('2026-12-20'), idOf('2026-05-01'), 'no-date-in-it', '7-2026-99-99T10:00:00Z-Player'].map((character) => counts(env, enter(env, { character })));
  same(seen, [4, 4, 1, 1], 'characters the Worker had never seen, by the date in their id');
}

// Nobody's word verifies a recovered character: not of the login that recovers it, not of a later one.
function nobodysWord(harness) {
  const env = world(harness);
  for (const [integrity, mark] of Object.values(SAID)) {
    const p = enter(env, { on: released({ env }), integrity, mark });
    same([counts(env, p), p.recovery], [4, { state: 'recovered', verified: false }], `flags ${integrity} "${mark}", without a proof`);
    for (const rule of [0, 2]) {
      const q = enter(env, { computer: p, integrity: 0, rule });
      same([counts(env, q), reasonOf(q), leagueXp(q)], [4, rule ? 'character_not_verified' : 'start_unknown', undefined], `a computer of rule ${rule} that says it is clean, later`);
    }
  }
  const never = enter(env, { integrity: -1 });
  same([counts(env, never), counts(env, enter(env, { on: never, integrity: 0 }))], [4, 0], 'one that never had a mark, once a computer saw it made');
}

const AGES = [1, 89, 90, 91, 180, 365, 730, 1826, 3652];
const dayOf = (time) => new Date(time).toISOString().slice(0, 10);

function howeverLate(harness) {
  for (const age of AGES) {
    const env = world(harness);
    const first = recovered(env);
    const [seen, undated] = [marked({ env }), marked({ env, character: `undated-${++made}` })];
    env.advance(age * DAY);
    if (age % 2) restart(env);
    const states = (options) => { const q = enter(env, options); return [q.recovery?.state, counts(env, q), reasonOf(q)]; };
    same(states({ computer: seen }), ['recovered', 0, 'counted'], `after ${age} days, a character the Worker had verified`);
    same(states({ computer: undated }), ['recovered', 0, 'counted'], `after ${age} days, one it knew, without a date`);
    same(states({ character: idOf('2026-12-20') }), ['recovered', 4, 'character_not_verified'], `after ${age} days, one it had never seen`);
    same(states({ computer: first }), ['recovered', 0, 'counted'], `after ${age} days, the second computer of one recovered before`);
    same(rowOf(env, first).granted, NOW, `after ${age} days, the date of its recovery`);
    for (const character of [idOf(dayOf(NOW + 2 * DAY)), idOf(dayOf(env.clock.now + 2 * DAY)), `undated-${++made}`]) {
      const p = enter(env, { character });
      same([p.recovery, counts(env, p)], [{ state: 'refused', verified: false }, 1], `after ${age} days, a character made since`);
      same([enter(env, { on: p, integrity: 0 }).recovery?.state, counts(env, p)], ['refused', 1], `after ${age} days, the same without a mark on its computer`);
    }
  }
  const env = world(harness);
  env.host.sql.run("DELETE FROM meta WHERE k = 'recovery_opened'");
  same(enter(env).recovery.state, 'refused', 'without a record of when the recovery opened');
}

// ---- once ----

function onceOnly(harness) {
  const env = world(harness);
  let p = recovered(env);
  const decision = () => { const { stored, ...rest } = rowOf(env, p); expect(stored & 1, 'an earlier Worker would show it'); return rest; };
  const first = decision();
  same([first.counts, first.granted], [0, NOW], 'the first login');
  named(p, 700);
  const still = (what) => {
    same(decision(), first, `the decision ${what}`);
    same(leagueXp(p), 700, `the league XP ${what}`);
    same(counter(env, 'character_recovered'), 1, `recoveries ${what}`);
  };
  for (let i = 2; i <= 100; i++) {
    env.advance(10_000);
    enter(env, { on: p, integrity: 0 });
  }
  still('after 100 logins');
  restart(env);
  p = enter(env, { computer: p, integrity: 0 });
  still('after a restart of the Worker');
  p = enter(env, { computer: p, integrity: -1 });
  still('after a reinstallation, or from a computer that never saw it');
  p = enter(env, { computer: p });
  still('after an old copy of the record, or a second computer with its own old mark');
  same(p.recovery, { state: 'recovered', verified: true }, 'what the second computer is told');
  enter(env, { on: p, armor: 'other', level: 1 });
  still('after another class and level');

  env.advance(60_000);
  enter(env, { on: p, mark: 'cheat' });
  same(counts(env, p), 1, 'a cheat after the recovery');
  const reports = { 'a clean report': [0, ''], 'a reinstallation': [-1, ''], 'an old copy of the record': [1, 'legacy'], 'a mark made late': [1, 'late'], 'an unknown record': [4, ''] };
  for (const [what, [integrity, mark]] of Object.entries(reports)) {
    for (const how of ['on', 'computer', 'restart']) {
      env.advance(60_000);
      if (how === 'restart') restart(env);
      const q = enter(env, { [how === 'on' ? 'on' : 'computer']: p, integrity, mark });
      same([counts(env, q) & 3, reasonOf(q)], [1, 'character_modified'], `after a cheat, ${what} (${how})`);
      expect(q.recovery?.state !== 'recovered', `after a cheat, ${what} (${how}): recovered again`);
      p = q;
    }
  }
  released({ env, on: p, integrity: 0 });
  same([counts(env, p) & 3, rowOf(env, p).granted, counter(env, 'character_recovered')], [1, NOW, 1], 'after a cheat, a client of 0.3.0 that says it is clean');
}

function knownCheatFirst(harness) {
  const env = world(harness);
  for (const mark of ['cheat', 'late', 'something else', 7]) {
    let p = enter(env, { mark });
    same([counts(env, p), p.recovery], [1, { state: 'marked', verified: false }], `a first login with the mark "${mark}"`);
    for (const [integrity, said] of [[1, 'legacy'], [0, ''], [-1, ''], [1, 'cheat']]) {
      p = enter(env, { computer: p, integrity, mark: said });
      same([counts(env, p) & 3, rowOf(env, p).granted], [1, 0], `"${mark}", then flags ${integrity} "${said}"`);
    }
    same(reasonOf(p), 'character_modified', `"${mark}": a mission`);
  }
  const p = released({ env, integrity: 1 });
  enter(env, { on: p, mark: 'cheat' });
  enter(env, { on: p });
  same(counts(env, p), 1, 'a mark of 0.3.0 whose cheat became known before the recovery');
  same(counter(env, 'character_recovered'), 0, 'recoveries');
}

// ---- nobody else ----

function nobodyElse(harness) {
  const env = world(harness);
  const character = idOf('2026-12-20', 'SameName');
  const a = marked({ env, character });
  const other = marked({ env, computer: a, character: idOf('2026-12-20', 'SameName') });
  const stranger = marked({ env, character });
  const friend = marked({ env, character: idOf('2026-12-20', 'SameName') });
  const everyone = () => [a, other, stranger, friend].map((p) => counts(env, p));
  same(everyone(), [1, 1, 1, 1], 'before');
  const back = enter(env, { computer: a });
  same(everyone(), [0, 1, 1, 1], 'the same account, id, name and class: who is recovered with one of them');
  same([reasonOf(back, 500), reasonOf(back, 500, { character: other.character })], ['counted', 'character_modified'], 'missions of the two characters');
  same([reasonOf(stranger), reasonOf(friend)], ['character_modified', 'character_modified'], 'missions of the others');
  enter(env, { on: stranger, mark: 'cheat' });
  same([everyone(), reasonOf(back, 500)], [[0, 1, 1, 1], 'counted'], 'after a cheat of the same id on another account');
  same([enter(env, { on: friend }).recovery.state, everyone()], ['recovered', [0, 1, 1, 0]], 'the recovery of the other account');
  // Deleted and made again: the game gives a new character a new id.
  const again = enter(env, { on: back, character: idOf('2026-12-28', 'SameName'), mark: 'cheat' });
  same([counts(env, again), counts(env, a)], [1, 0], 'a new character with a cheat, and the one recovered before');
}

// ---- clients of version 0.3.0 ----

function oldClients(harness) {
  for (const build of BUILDS) {
    const env = world(harness);
    let old = marked({ env, build });
    for (let i = 0; i < 3; i++) old = released({ env, on: old, build });
    same([counts(env, old), old.recovery, reasonOf(old)], [1, undefined, 'character_modified'], 'a client of 0.3.0 alone');
    const p = enter(env, { computer: old, build });
    same([counts(env, p), reasonOf(p, 500)], [0, 'counted'], 'the update');
    const stays = rowOf(env, p);
    released({ env, on: old, build });
    same([rowOf(env, p), reasonOf(old), invades(env, old, build)], [stays, 'mark_unsettled', 'not_eligible'], 'the old client again, with its old mark');
    same(ask(old, 'score.record', { board: 3, score: 9 }).result, { recorded: false, excluded: true }, 'a score of it');
    same([reasonOf(p, 600), leagueXp(p)], ['counted', 1100], 'the updated computer at the same time');
    released({ env, on: old, integrity: 0, build });
    same([reasonOf(old, 50), scored(old, 9), leagueXp(p)], ['start_unknown', { recorded: false, excluded: true, reason: 'start_unknown' }, 1100], 'an old client without a mark');
    same([old.c.call('room.create', current.ROOM).code, ask(old, 'getCurrentLeagueGroupData').status], ['ok', 'ok'], 'its co-op, and its league');
    old.c.call('room.leave', {});
    const other = released({ env, integrity: 0, build });
    same([reasonOf(other, 50), scored(other, 9, 5).recorded, leagueXp(other)], ['counted', true, 50], 'an old client whose character needed no recovery');
    released({ env, on: old, build });
    enter(env, { on: p, integrity: 0, build });
    same([reasonOf(p, 50), counts(env, p)], ['counted', 0], 'and back to the updated one');
    same([counter(env, 'character_recovered'), counter(env, 'character_unsettled')], [1, 2], 'recoveries, and logins with an old mark');
  }
}

function marksMadeLate(harness) {
  const env = world(harness);
  let p = recovered(env);
  named(p, 400);
  const q = enter(env, { computer: p, mark: 'late' });
  same([q.recovery, counts(env, p), reasonOf(q)], [{ state: 'unsettled', verified: false }, 0, 'mark_unsettled'], 'a mark of 0.3.0 made after the recovery');
  same(ask(q, 'getCurrentLeagueGroupData').status, 'ok', 'its league');
  env.advance(3 * 365 * DAY);
  same(enter(env, { on: q, mark: 'late' }).recovery.state, 'unsettled', 'the same three years later');
  p = enter(env, { computer: p });
  same([p.recovery.state, reasonOf(p), counts(env, p)], ['recovered', 'counted', 0], 'a second computer with the old mark, three years later');
  same(enter(env, { on: p, integrity: 3, mark: 'legacy' }).recovery.verified, false, 'one with an editor mark too');
  same(counts(env, p), 2, 'the editor mark, which stays');
}

// ---- several computers of one account ----

// How a computer comes back to a character recovered elsewhere, by what its files then say.
const COMPUTERS = {
  'updated from 0.3.0': [1, 'legacy'], 'a portable copy with the old record': [1, 'legacy'], 'an old backup of the whole profile': [1, 'legacy'],
  'an interrupted update': [1, 'legacy'], 'a new installation': [-1, ''], 'no record any more': [-1, ''], 'a damaged record': [-1, ''], 'recovered before': [0, ''],
};
function severalComputers(harness) {
  const orders = (list) => (list.length < 2 ? [list] : list.flatMap((x, i) => orders(list.toSpliced(i, 1)).map((rest) => [x, ...rest])));
  for (const build of BUILDS) {
    const env = world(harness);
    let first = enter(env, { on: marked({ env, build }), build });
    named(first, 1000);
    const decided = () => { const { stored, ...rest } = rowOf(env, first); return rest; };
    const decision = decided();
    env.advance(730 * DAY);
    for (const [what, [integrity, mark]] of Object.entries(COMPUTERS)) {
      if (integrity) restart(env);
      const q = enter(env, { computer: first, integrity, mark, build });
      same([decided(), reasonOf(q, 5)], [decision, 'counted'], `${build}, two years later: ${what}`);
      same([q, enter(env, { on: q, integrity, mark, build })].map(({ recovery }) => recovery), Array(2).fill({ state: 'recovered', verified: true }), `${what}: what it is told, and after a lost answer`);
      same(decided(), decision, `${what}, the answer lost`);
      same(leagueXp(q), 5 * (Object.keys(COMPUTERS).indexOf(what) + 1), `${what}: the league`);
    }
    same(counter(env, 'character_recovered'), 1, `${build}: recoveries`);
    first = enter(env, { computer: first, integrity: 0, build });
    const three = [1, 2, 3].map(() => enter(env, { computer: first, build }));
    same(three.map((q) => reasonOf(q, 10)), Array(3).fill('counted'), 'three computers at once');
  }
  // The new cheat of one computer, and the old marks of the others, in every order.
  const logins = { recovery: [1, 'legacy'], cheat: [1, 'cheat'], old: [1, 'legacy'], clean: [0, ''], released: [1, '', 0] };
  for (const order of orders(Object.keys(logins))) {
    const env = world(harness);
    const p = marked({ env });
    let cheated = false;
    for (const name of order) {
      env.advance(400 * DAY);
      const [integrity, mark, rule] = logins[name];
      const q = enter(env, { computer: p, integrity, mark, ...(rule !== undefined && { rule }) });
      cheated ||= name === 'cheat';
      const reason = reasonOf(q);
      expect(!cheated || (reason === 'character_modified' && counts(env, p) & 1 && q.recovery?.state !== 'recovered'), `${order.join(', ')}: ${name} after the new cheat: ${reason}`);
      expect(cheated || name === 'released' || reason === 'counted', `${order.join(', ')}: ${name} before it: ${reason}`);
    }
    same([counts(env, p) & 1, counter(env, 'character_recovered') <= 1], [1, true], `${order.join(', ')}: at the end`);
  }
}

// ---- when a mission began ----

const SECOND = 1000;
const MINUTE = 60 * SECOND;
const HOUR = 60 * MINUTE;
// What the connection went through between the recovery `q` and the mission's end: `p` had signed in before it.
const CONNECTIONS = {
  'the login that recovered it': ({ q }) => q,
  'a later login': ({ env, q }) => enter(env, { on: q, integrity: 0 }),
  'an earlier login that is still active': ({ p }) => p,
  'a new connection without a login': ({ env, q }) => { q.c.drop(); return secondComputer(env, q); },
  'a new connection with one': ({ env, q }) => { q.c.drop(); return enter(env, { computer: q, integrity: 0 }); },
  'a restarted Worker': ({ env, q }) => { restart(env); return secondComputer(env, q); },
  'a restarted Worker and a login': ({ env, q }) => { restart(env); return enter(env, { computer: q, integrity: 0 }); },
  'another computer': ({ env, q }) => enter(env, { computer: q, integrity: -1 }),
  'a seat in co-op': ({ q }) => host(q),
};
const AFTER_IT = [0, SECOND, 5 * SECOND, MINUTE, HOUR, 12 * HOUR - MINUTE, 12 * HOUR, 12 * HOUR + MINUTE, DAY];

function startOfAMission(harness) {
  for (const [what, connect] of Object.entries(CONNECTIONS)) {
    for (const later of AFTER_IT) {
      const env = world(harness);
      const p = marked({ env });
      const early = enter(env, { on: p, integrity: 0, mark: '', rule: 0 });
      env.advance(HOUR);
      const running = env.clock.now - 1;
      const q = enter(env, { computer: p });
      same([early.time, q.time], [undefined, running + 1], 'the time that clients of 0.3.0 and updated ones are told');
      env.advance(later);
      const began = env.clock.now;
      const c = connect({ env, p: { ...early, rule: 2 }, q });
      const where = `${what}, ${later / SECOND} s after the recovery`;
      env.advance(20 * MINUTE);
      const [old, fresh] = [runId(), runId()];
      same(reasonOf(c, 9000, { run: old, began: running }), 'before_recovery', `${where}: a mission from 1 ms before it`);
      same([0, 1, 2].map((retry) => reasonOf(c, 700, { run: fresh, began, retry })), ['counted', 'duplicate_submission', 'duplicate_submission'], `${where}: a new mission, sent three times`);
      same(reasonOf(c, 9000, { run: old, began: running, retry: 3 }), 'before_recovery', `${where}: the old one again`);
      same([leagueXp(c), env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs WHERE run IN (?, ?)', old, fresh).n], [700, 1], `${where}: what counts`);
    }
  }
  // Longer than any limit there could be: a mission interrupted for days, its round over, its Worker restarted.
  const env = world(harness);
  const p = marked({ env });
  const old = env.clock.now;
  env.advance(1);
  const q = enter(env, { on: p });
  const fresh = env.clock.now;
  for (const pause of [DAY, 8 * DAY, 400 * DAY]) {
    env.advance(pause);
    restart(env);
    const c = secondComputer(env, q);
    same([reasonOf(c, 9000, { began: old }), reasonOf(c, 70, { began: fresh })], ['before_recovery', 'counted'], `missions that end ${pause / DAY} days later`);
    same(leagueXp(c), 70, `the round ${pause / DAY} days later`);
  }
  // Begun without a login, so the game knows only for how long it has gone on; the login that recovers it comes during it.
  const lone = marked({ env });
  env.advance(HOUR);
  const back = enter(env, { computer: lone });
  same([reasonOf(back, 9000, { age: 1 }), reasonOf(back, 60, { age: 0 })], ['before_recovery', 'counted'], 'a mission that goes on during the recovery, and one from right after it');
  env.advance(HOUR);
  same([reasonOf(back, 9000, { age: HOUR + 1 }), reasonOf(back, 60, { age: HOUR })], ['before_recovery', 'counted'], 'the same an hour later');
  for (const value of ['', 'x', -1, 1.5, null, {}, 2 ** 60]) same(reasonOf(back, 700, { began: value }), 'start_unknown', `a start ${show(value)}`);
  same(reasonOf(back, 9000, { began: env.clock.now - 3 * HOUR, age: 0 }), 'before_recovery', 'a start and an age');
  // Another character of the account has its own recovery.
  const other = marked({ env, computer: lone, character: idOf() });
  const both = env.clock.now;
  env.advance(HOUR);
  enter(env, { on: other });
  same([reasonOf(back, 700, { began: both }), reasonOf(other, 700, { began: both })], ['counted', 'before_recovery'], 'two characters, one recovered later');
  for (const character of [idOf(), idOf('2026-12-29')]) same(reasonOf(enter(env, { character, integrity: 0 }), 700, { began: 0 }), 'counted', 'a character that needed no recovery');
}

// Version 0.3.0 sends the same bytes for a mission from before the recovery as for one from after it.
function startOfOldClients(harness) {
  const spoken = ({ late }) => {
    const env = world(harness);
    const p = marked({ env, character: '1-2026-12-20T10:00:00.00Z-Player' });
    const requests = [];
    const { call } = p.c;
    p.c.call = (type, body) => { requests.push(show([type, body])); return call.call(p.c, type, body); };
    if (!late) env.advance(HOUR); // the mission begins, then the other computer
    const other = enter(env, { computer: p });
    if (late) env.advance(HOUR); // the other computer, then the mission
    released({ env, on: p, integrity: 0 }); // its connection was lost and comes back
    const run = 'a'.repeat(32);
    const answer = [submit(p, { score: 9000, aliens_killed: 40, league_group_id: 1 }, run).reason, named({ ...p, rule: 0 }, 9000, { run }).reason];
    return { requests, answer, xp: leagueXp(other) ?? 0, next: reasonOf(other, 70) };
  };
  const [before, after] = [spoken({ late: false }), spoken({ late: true })];
  expect(before.requests.length > 2, 'nothing was compared');
  same(after.requests, before.requests, 'what the two missions send');
  for (const [what, { answer, xp, next }] of Object.entries({ before, after })) same([answer, xp, next], [['start_unknown', 'start_unknown'], 0, 'counted'], `a mission from ${what} the recovery, by a client of 0.3.0`);
}

function startOverInvasions(harness) {
  const env = world(harness);
  const p = marked({ env });
  const running = env.clock.now;
  env.advance(HOUR);
  const q = enter(env, { on: p });
  const squad = enter(env, { integrity: 0 });
  const { room } = squad.c.call('room.create', SQUAD);
  same(q.c.call('room.join', { room: room.id, role: 'invader' }).code, 'ok', 'an invasion right after the recovery');
  env.advance(MINUTE);
  same([reasonOf(q, 9000, { began: running }), reasonOf(q, 300), reasonOf(squad, 200)], ['before_recovery', 'counted', 'counted'], 'missions during it');
  q.c.call('room.leave', { room: room.id });
  same([reasonOf(q, 9000, { began: running }), reasonOf(q, 30), leagueXp(q), leagueXp(squad)], ['before_recovery', 'counted', 330, 200], 'and after it');
}

// ---- nothing from before counts ----

function nothingRetroactive(harness) {
  const env = world(harness);
  const watcher = enter(env, { integrity: 0, country: 'de' });
  let p = released({ env, integrity: 0 });
  const [first, refused, large] = [runId(), runId(), runId()];
  same(reasonOf(p, 3000, { run: first }), 'counted', 'a mission before the mark');
  ask(p, 'score.record', { board: 3, score: 777 });
  released({ env, on: p });
  const before = env.clock.now;
  env.advance(1);
  same(reasonOf(p, 9000, { run: refused }), 'character_modified', 'one during it');
  const rows = env.host.sql.all('SELECT * FROM unx_runs ORDER BY rowid');
  figures(watcher);
  p = enter(env, { on: p });
  same(counts(env, p), 0, 'the recovery');
  const nothing = (when) => {
    same([leagueXp(p) ?? 0, figures(watcher).br, board(watcher)], [0, undefined, []], `XP, country and scores ${when}`);
    same(env.host.sql.all('SELECT * FROM unx_runs ORDER BY rowid'), rows, `the stored missions ${when}`);
  };
  nothing('right after it');
  same(reasonOf(p, 3000, { run: first }), 'duplicate_submission', 'the counted mission sent again');
  same([1, 2, 3].map((retry) => resend(p, 9000, refused, retry).reason), Array(3).fill('start_unknown'), 'the refused one sent again by version 0.3.0');
  same(named(p, 9000, { run: refused, retry: 3, began: before }).reason, 'before_recovery', 'the refused one sent again');
  nothing('after old missions sent again');
  restart(env);
  watcher.c = secondComputer(env, watcher).c;
  p = enter(env, { computer: p, integrity: 0 });
  nothing('after a restart');
  env.advance(1000);
  same(reasonOf(p, 11_253_582, { run: large }), 'counted', 'a mission above 10 million XP');
  for (let i = 0; i < 3; i++) same(reasonOf(p, 11_253_582, { run: large }), 'duplicate_submission', 'the same again');
  same([leagueXp(p), figures(watcher).br, league(p).current.tier_index], [11_253_582, [11_253_582, 40], 0], 'league XP, country XP and kills, once');
  same(reasonOf(p, 3000, { run: first }), 'duplicate_submission', 'the old mission once more');
  same(leagueXp(p), 11_253_582, 'the league XP after it');
  env.advance(DAY);
  same(named(p, 80, { retry: 3 }).reason, 'counted', 'a resend of a mission from after the recovery');
  same(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, 3, 'stored missions');
}

function roundsAlreadyOver(harness) {
  const env = world(harness);
  const others = Array.from({ length: 9 }, () => enter(env, { integrity: 0 }));
  others.forEach((o, i) => named(o, (i + 1) * 100));
  let p = released({ env, integrity: 0 });
  named(p, 5000);
  released({ env, on: p });
  const past = (o) => league(o).concluded.at(0);
  const names = (view) => [view.members_promote, view.members_remain, view.members_demote].map((zone) => zone.map((m) => [m.id, m.score]));
  env.advance(8 * DAY);
  named(others[0], 10);
  const before = names(past(others[0]));
  p = enter(env, { on: p });
  same([counts(env, p), league(p).current], [0, undefined], 'the recovery, a round later: no league before a mission');
  same(names(past(others[0])), before, 'the round that is over');
  same(members(past(p)).find((m) => m.id === p.id).score, 0, 'its old XP');
  named(p, 60);
  same([league(p).current.tier_index, leagueXp(p)], [0, 60], 'the tier of the next round');
  // Another one with a mission in the running round.
  const late = released({ env, integrity: 0 });
  named(late, 9000);
  env.host.sql.run('DELETE FROM unx_league_members WHERE account = ?', late.c.account);
  released({ env, on: late });
  enter(env, { on: late });
  enter(env, { on: late, integrity: 0 });
  same(league(late).current, undefined, 'a league from a mission before the recovery');
  same(names(past(others[0])), before, 'the round that is over, at the end');
}

function scoresAfter(harness) {
  const env = world(harness);
  const others = [10, 20, 20].map((score) => { const o = enter(env, { integrity: 0 }); scored(o, score, 3); return o; });
  let p = released({ env, integrity: 0 });
  scored(p, 900, 3);
  scored(p, 50, 4);
  same(board(others[0]), [900, 20, 20, 10], 'before the mark');
  released({ env, on: p });
  p = enter(env, { on: p });
  same([board(others[0]), board(others[0], 4)], [[20, 20, 10], []], 'the boards after the recovery');
  same(scored(p, 15, 3), { recorded: true, rank: 3, verified: true }, 'a new score, lower than the hidden one');
  same(scored(p, 999, 3, { began: NOW - 1 }), { recorded: false, excluded: true, reason: 'before_recovery' }, 'a score of a mission from before the recovery');
  same(board(others[0]), [20, 20, 15, 10], 'the board with it');
  same(scored(p, 14, 3).recorded, false, 'a worse one');
  scored(p, 21, 3);
  same([board(others[0]), board(others[0], 4)], [[21, 20, 20, 10], []], 'a better one, and the other board');
  same(env.host.sql.get('SELECT score FROM unx_scores WHERE board = 4').score, 50, 'the hidden score, stored');
  enter(env, { on: p, mark: 'cheat' });
  same(board(others[0]), [20, 20, 10], 'the board after a cheat');
}

function invasionAfter(harness) {
  const env = world(harness);
  const cases = { 'a mark of 0.3.0, old client': [{ rule: 0 }, 'not_eligible'], 'recovered and unknown': [{}, 'not_eligible'],
    'a known cheat': [{ mark: 'cheat' }, 'not_eligible'], 'an editor': [{ integrity: 3 }, 'not_eligible'] };
  for (const [what, [login, wanted]] of Object.entries(cases)) same(invades(env, enter(env, login)), wanted, `an invasion by ${what}`);
  const p = recovered(env);
  const second = enter(env, { computer: p, mark: 'late' });
  same([invades(env, p), invades(env, second)], ['ok', 'not_eligible'], 'an invasion from the recovered computer, and from one with a late mark');
  second.c.drop();
  // The seat keeps what its login said over a restart of the Worker.
  const seat = (q) => { const { room, me } = q.c.call('room.create', current.ROOM); return { room: room.id, member: me }; };
  const seats = [p, enter(env, { mark: 'late', computer: recovered(env) })].map((q) => [q, seat(q)]);
  restart(env);
  const answers = seats.map(([q, room]) => {
    const c = secondComputer(env, q).c;
    same(c.call('room.resume', room).code, 'ok', 'the seat retaken');
    return ask({ c }, 'submitMissionEndStats', { data: { score: 100, aliens_killed: 1 }, run: runId(), began: env.clock.now }).reason;
  });
  same(answers, ['counted', 'mark_unsettled'], 'missions of the two seats after a restart');
}

// ---- every order, against a list kept by the test ----

function anyOrder(harness) {
  let [hidden, shown] = [0, 0];
  for (const seed of [1, 2, 3, 4, 5]) {
    const env = world(harness);
    const random = randomOf(seed);
    const of = (list) => list[random(list.length)];
    const watcher = enter(env, { integrity: 0, statistics: false });
    const accounts = Array.from({ length: 3 }, (_, a) => ({ a, share: true, country: 'br', p: null }));
    const heroes = accounts.flatMap((account) => [0, 1].map(() => ({ account, character: idOf(), marked: false, decided: '', runs: [], local: [0, ''] })));
    const missions = [];
    // Each was verified by the Worker once.
    const start = (hero) => { login(hero, 0, ''); mission(hero, false); };
    const login = (hero, integrity, mark, rule = 2) => {
      const { account } = hero;
      const options = { character: hero.character, integrity, mark, rule, country: account.country, statistics: account.share };
      account.p = account.p ? enter(env, { on: account.p, ...options }) : enter(env, options);
      const known = hero.marked; // to the Worker, before this login: what it never marked counted all along
      if (integrity & 1 && !hero.decided && (rule === 0 || mark === 'legacy')) hero.marked = true;
      if (rule === 0) return hero.decided === 'recovered' && integrity === 1;
      if (mark === 'cheat') hero.decided = 'cheat';
      else if (!hero.decided && hero.marked) {
        hero.decided = 'recovered';
        if (known) for (const m of hero.runs) m.hidden = true;
      }
      return false;
    };
    const clean = (hero) => hero.decided === 'recovered' || (hero.decided === '' && !hero.marked);
    const mission = (hero, unsettled) => {
      const m = { hero, xp: of([MOST, 1, 5000, 12_000_000]), run: runId(), country: hero.account.country };
      const wanted = unsettled ? 'mark_unsettled' : !clean(hero) ? 'character_modified' : hero.account.share ? 'counted' : 'statistics_private';
      same(named({ ...hero.account.p, character: hero.character }, m.xp, { run: m.run }).reason, wanted, `seed ${seed}: a mission`);
      if (wanted === 'counted') { hero.runs.push(m); missions.push(m); }
    };
    const steps = {
      play: (hero) => mission(hero, login(hero, 0, '')),
      defect: (hero) => mission(hero, login(hero, 1, '', 0)),
      update: (hero) => mission(hero, login(hero, 1, 'legacy')),
      cheat: (hero) => { if (random(3) === 0) login(hero, 1, 'cheat'); },
      share: ({ account }) => { account.share = random(3) > 0; },
      move: ({ account }) => {
        if (!account.p) return;
        account.country = of(['br', 'de', 'jp']);
        account.p.c.call('profile.set', { country: account.country });
      },
      again: () => { const m = missions.length && of(missions); if (m && clean(m.hero) && m.hero.account.share) { const unsettled = login(m.hero, 0, ''); expect(!unsettled, 'a clean login'); same(named(m.hero.account.p, m.xp, { run: m.run }).reason, 'duplicate_submission', `seed ${seed}: a mission sent again`); } },
      restart: () => {
        const worker = env.lobby.constructor;
        if (random(2)) restart(env, of([ReleasedLobby, FixedLobby]));
        restart(env, worker);
        for (const q of [watcher, ...accounts.map(({ p }) => p)]) if (q) q.c = secondComputer(env, q).c;
      },
    };
    heroes.forEach(start);
    for (let step = 0; step < 160; step++) {
      const name = of(['play', 'play', 'play', 'defect', 'update', 'cheat', 'share', 'move', 'again', 'restart']);
      env.advance(5000);
      steps[name](of(heroes));
      if (step % 4) continue;
      const wanted = {};
      const counted = missions.filter((m) => !m.hidden && clean(m.hero));
      for (const country of ['br', 'de', 'jp']) {
        // A login without statistics is what stops an account from sharing them.
        const here = counted.filter((m) => m.country === country && env.host.sql.get('SELECT statistics AS s FROM unx_players WHERE account = ?', m.hero.account.p.c.account).s === 1);
        if (here.length) wanted[country] = [Math.floor(here.reduce((n, m) => n + m.xp, 0) / new Set(here.map((m) => m.hero.account)).size), 40 * here.length];
      }
      same(figures(watcher), wanted, `seed ${seed}, step ${step} (${name}): the countries`);
      for (const account of accounts) {
        const xp = counted.filter((m) => m.hero.account === account).reduce((n, m) => n + m.xp, 0);
        if (account.p && league(account.p).current) same(leagueXp(account.p), env.host.sql.get('SELECT statistics AS s FROM unx_players WHERE account = ?', account.p.c.account).s ? Math.min(xp, MOST) : 0, `seed ${seed}, step ${step} (${name}): league XP`);
      }
    }
    hidden += missions.filter((m) => m.hidden).length;
    shown += missions.filter((m) => !m.hidden && m.hero.decided === 'recovered').length;
  }
  expect(hidden > 5 && shown > 20, `only ${hidden} hidden missions and ${shown} new ones of recovered characters`);
}

// ---- failures and races ----

function whicheverWriteFails(harness) {
  let position = 0;
  for (let failed = true; failed; position++) {
    expect(position < 25, 'the login never succeeds');
    const env = world(harness, { log: () => {} });
    const watcher = enter(env, { integrity: 0, country: 'de' });
    const p = released({ env, integrity: 0 });
    named(p, 1000);
    figures(watcher);
    named(p, 2000); // not summed yet
    released({ env, on: p });
    const { sql } = env.host;
    const original = sql.run;
    let left = position;
    failed = false;
    sql.run = (query, ...args) => {
      if (left-- === 0) { failed = true; throw new Error('disk full'); }
      return original(query, ...args);
    };
    try { enter(env, { on: p }); } catch { /* the game got no answer */ }
    sql.run = original;
    const where = `write ${position + 1} failed`;
    const { logins } = sql.get('SELECT logins FROM unx_players WHERE account = ?', p.c.account);
    same([counts(env, p), sql.get('SELECT COUNT(*) AS n FROM unx_recoveries').n], logins === 3 ? [0, 1] : [1, 0], `${where}: the decision, with the login that made it`);
    same(figures(watcher).br, undefined, `${where}: the country`);
    env.advance(1000);
    const back = enter(env, { on: p });
    same([back.recovery, rowOf(env, p).granted], [{ state: 'recovered', verified: true }, logins === 3 ? NOW : NOW + 1000], `${where}: the next login`);
    same([reasonOf(back, 70), figures(watcher).br, leagueXp(back)], ['counted', [70, 40], 70], `${where}: a mission after it`);
  }
  expect(position > 6, `the login has only ${position - 1} writes to fail`);
}

function races(harness) {
  const env = world(harness);
  // Two computers of the account sign in at once: a mission between the two logins stays.
  let first = marked({ env });
  const second = enter(env, { computer: first });
  same(reasonOf(second, 300), 'counted', 'a mission after the first login');
  first = enter(env, { on: first });
  same([first.recovery.state, leagueXp(first), counter(env, 'character_recovered')], ['recovered', 300, 1], 'the second login');
  same(reasonOf(first, 5), 'counted', 'a mission after both');
  // The answer to a login was lost, the game signs in again.
  const lost = recovered(env);
  named(lost, 40);
  same([enter(env, { on: lost }).recovery, leagueXp(lost)], [{ state: 'recovered', verified: true }, 40], 'a login repeated because its answer was lost');
  // A cheat on one computer and the old mark of the other, in either order.
  for (const order of [['cheat', 'legacy'], ['legacy', 'cheat']]) {
    const p = marked({ env });
    const state = (mark) => enter(env, { computer: p, mark }).recovery?.state ?? 'nothing';
    same([order.map(state), counts(env, p)], [order[0] === 'cheat' ? ['marked', 'nothing'] : ['recovered', 'marked'], 1], `${order.join(', then ')}`);
    same([state('legacy') !== 'recovered', counts(env, p)], [true, 1], `${order.join(', then ')}, then an old mark that arrives late`);
  }
}

// ---- the database ----

const RECOVERY_TABLE = "SELECT name FROM sqlite_master WHERE name = 'unx_recoveries'";
// A database of the Worker of 0.3.0 with a marked and a clean character.
function releasedDatabase() {
  const env = current.makeLobby({ now: NOW - DAY, log: () => {} });
  env.host = new LocalHost(sqliteStore(), { now: () => env.clock.now, log: () => {} });
  env.lobby = new ReleasedLobby(env.host, {});
  env.connect = (ip) => new current.Client(env.lobby, env.host, ip);
  const [marked, clean] = [released({ env, integrity: 0 }), released({ env, integrity: 0, country: 'de' })];
  named(marked, 800);
  named(clean, 200);
  released({ env, on: marked });
  env.clock.now = NOW;
  return { env, marked, clean };
}
const meta = (env, k) => env.host.sql.get('SELECT v FROM meta WHERE k = ?', k)?.v;

function migration(harness) {
  const Worker = harness.makeLobby().lobby.constructor;
  let undone = 0;
  let position = 0;
  for (let failed = true; failed; position++) {
    expect(position < 60, 'the migration never succeeds');
    const { env, marked, clean } = releasedDatabase();
    const { sql } = env.host;
    const original = sql.run;
    let left = position;
    failed = false;
    sql.run = (query, ...args) => {
      if (left-- === 0) { failed = true; throw new Error('disk full'); }
      return original(query, ...args);
    };
    try { restart(env, Worker); } catch { /* the object starts again */ }
    sql.run = original;
    const where = `write ${position + 1} of the migration failed`;
    const whole = meta(env, 'schema') === '20';
    same([sql.all(RECOVERY_TABLE).length, meta(env, 'recovery_opened') ?? 'none'], whole ? [1, String(NOW)] : [0, 'none'], `${where}: what is left of it`);
    if (failed && !whole) undone += 1;
    env.clock.now = NOW + 5000;
    restart(env, Worker);
    same([meta(env, 'schema'), meta(env, 'recovery_opened')], ['20', String(whole ? NOW : NOW + 5000)], `${where}: the next start`);
    same([enter(env, { computer: marked }).recovery.state, leagueXp(enter(env, { computer: clean, integrity: 0 }))], ['recovered', 200], `${where}: the characters`);
  }
  expect(undone > 3, `only ${undone} writes of the migration were undone`);
  // Half a migration of another tool, and rows and flags this Worker does not know.
  const { env, marked } = releasedDatabase();
  env.host.sql.run(`CREATE TABLE unx_recoveries (account TEXT NOT NULL, character TEXT NOT NULL, granted INTEGER NOT NULL, integrity INTEGER NOT NULL,
    runs_after INTEGER NOT NULL DEFAULT 0, scores_from INTEGER NOT NULL DEFAULT 0, unsettled INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (account, character))`);
  env.host.sql.run('ALTER TABLE unx_characters ADD COLUMN of_a_later_version TEXT');
  env.host.sql.run("INSERT INTO meta (k, v) VALUES ('of_a_later_version', '1')");
  store(env, marked, 65);
  restart(env, Worker);
  same([enter(env, { computer: marked }).recovery, counts(env, marked), meta(env, 'of_a_later_version')], [{ state: 'recovered', verified: false }, 64, '1'], 'a database with unknown rows');
  // An empty one.
  const empty = world(harness);
  same([meta(empty, 'schema'), meta(empty, 'recovery_opened'), empty.host.sql.get('SELECT COUNT(*) AS n FROM unx_recoveries').n], ['20', String(NOW), 0], 'an empty database');
}

// Deploys and rollbacks over the same database: `Earlier` stands for the Worker in between.
function deploysAndRollbacks(harness) {
  for (const [name, Earlier] of Object.entries({ 'the Worker of 0.3.0': ReleasedLobby, 'the last one without a recovery': FixedLobby })) {
    const { env, marked, clean } = releasedDatabase();
    const Worker = harness.makeLobby().lobby.constructor;
    const before = schemas(env.host.sql);
    restart(env, Worker);
    const p = enter(env, { computer: marked });
    const watcher = enter(env, { computer: clean, integrity: 0, country: 'de' });
    same([reasonOf(p, 90), leagueXp(p)], ['counted', 90], 'after the deploy');
    const decided = rowOf(env, marked);
    const refused = runId();
    for (let turn = 1; turn <= 3; turn++) {
      const where = `${name}, rollback ${turn}`;
      env.advance(40 * DAY);
      restart(env, Earlier);
      sameSchema(env.host.sql, before, `${where}: the schema`);
      const old = enter(env, { computer: marked, rule: turn % 2 ? 0 : 2, integrity: turn === 2 ? 1 : 0, mark: '' });
      same([rowOf(env, marked), old.recovery], [decided, undefined], `${where}: the decision`);
      expect(named(old, 50, { run: refused }).reason !== 'counted' && !Object.keys(figures(old)).includes('br'), `${where}: counts what it does not know`);
      same([invades(env, old), env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs WHERE run = ?', refused).n], ['not_eligible', 0], `${where}: an invasion, and the mission`);
      restart(env, Worker);
      watcher.c = secondComputer(env, watcher).c;
      const q = enter(env, { computer: marked, integrity: 0 });
      same([rowOf(env, marked), meta(env, 'recovery_opened')], [decided, String(NOW)], `${where}: the decision after the next deploy`);
      same([figures(watcher).br[0], members(league(q).concluded.at(-1)).find((m) => m.id === q.id)?.score], [90, 90], `${where}: what counts after it`);
    }
    // Marked by a cheat while the earlier Worker ran: it keeps no cause, but its clients report theirs again.
    enter(env, { computer: marked, mark: 'cheat' });
    restart(env, Earlier);
    enter(env, { computer: marked, integrity: 0 });
    restart(env, Worker);
    same([enter(env, { computer: marked }).recovery.state, counts(env, marked)], ['marked', 1], `${name}: a cheat over a rollback`);
  }
}

// Every Worker there was, in turns on one database, with a player whom none of it concerns.
function everyWorkerInTurns(harness) {
  const { env, marked: hero, clean } = releasedDatabase();
  const Worker = harness.makeLobby().lobby.constructor;
  const watcher = clean;
  const login = (more) => enter(env, { computer: hero, ...more });
  const others = () => env.host.sql.all('SELECT account, character, integrity, level FROM unx_characters WHERE account != ?', hero.c.account);
  const untouched = others();
  const refused = [];
  const earlier = (Earlier, what) => {
    env.advance(DAY / 4);
    restart(env, Earlier);
    watcher.c = secondComputer(env, watcher).c;
    const old = login({ rule: 0, integrity: 0 });
    refused.push([runId(), env.clock.now]);
    named(old, 5000, { run: refused.at(-1)[0] });
    same(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs WHERE run = ?', refused.at(-1)[0]).n, 0, `${what}: a mission, stored`);
    same([figures(watcher), others()], [{ de: [200, 40] }, untouched], `${what}: the countries, and the other player`);
  };
  let [xp, missions, decision] = [0, 0, null];
  const now = (what, marks = 0) => {
    env.advance(DAY / 4);
    restart(env, Worker);
    watcher.c = secondComputer(env, watcher).c;
    const q = login();
    decision ??= rowOf(env, hero);
    same([rowOf(env, hero).granted, rowOf(env, hero).runs_after, counts(env, hero) & 1], [decision.granted, decision.runs_after, marks], `${what}: the decision`);
    for (const [run, began] of refused) same(named(q, 5000, { run, retry: 3, began }).reason, marks ? 'character_modified' : 'before_recovery', `${what}: a mission refused before`);
    const reason = named(q, 70).reason;
    same(reason, marks ? 'character_modified' : 'counted', `${what}: a new mission`);
    if (!marks) { xp += 70; missions += 1; }
    same([leagueXp(q) ?? 0, figures(watcher).br, others()], [marks ? 0 : xp, marks ? undefined : [xp, 40 * missions], untouched], `${what}: the league, the countries and the other player`);
    same([league(q).current?.tier_index ?? 0, counter(env, 'character_recovered')], [0, 1], `${what}: the tier, and the recoveries`);
  };
  earlier(ReleasedLobby, 'the Worker of 0.3.0');
  earlier(FixedLobby, 'the Worker before the recovery');
  refused.length = 0; // their computers send them again within minutes, not after the update
  now('the recovery');
  now('a restart');
  earlier(ReleasedLobby, 'back to 0.3.0');
  earlier(FixedLobby, 'back to the one before the recovery');
  // A cheat while an earlier Worker runs is told again by the computer that keeps its cause, before its next mission.
  login({ mark: 'cheat' });
  restart(env, Worker);
  same(login({ mark: 'cheat' }).recovery.state, 'marked', 'a cheat told to the earlier Worker');
  now('the recovery again', 1);
  earlier(ReleasedLobby, 'back to 0.3.0 with a known cheat');
  now('the recovery at last', 1);
}

// ---- what it costs, and what it tells ----

function theCost(harness) {
  const costs = [];
  for (const [missions, characters] of [[5, 2], [20_000, 2], [20_000, 1500]]) {
    const env = world(harness);
    const p = released({ env, integrity: 0 });
    named(p, 100);
    for (let i = 0; i < characters; i++) env.host.sql.run('INSERT INTO unx_characters VALUES (?, ?, ?, ?, 30, 1, 1, 0, 0)', i < 40 ? p.c.account : `9${i}`, `other-${i}`, 'x', 'normal');
    moreMissions(env, missions);
    ask(p, 'countryStatsReport');
    released({ env, on: p });
    const cost = {
      recovery: statements(env, () => enter(env, { on: p })),
      login: statements(env, () => enter(env, { on: p, integrity: 0 })),
      sync: statements(env, () => enter(env, { on: p })),
      mission: statements(env, () => named(p, 100)),
      oldMark: statements(env, () => released({ env, on: p })),
      restart: statements(env, () => { env.lobby = new env.lobby.constructor(env.host, {}); }).reads,
    };
    costs.push(cost);
    same(cost, costs[0], `statements with ${missions} missions and ${characters} characters`);
  }
  const [{ login }] = costs;
  expect(login.reads <= 6 && login.writes <= 2, `a login without anything to decide takes ${show(login)}`);
  // In a seat, whose row keeps the login.
  const env = world(harness);
  const p = host(recovered(env));
  for (const integrity of [0, 1]) {
    env.advance(1000);
    same(statements(env, () => enter(env, { on: p, integrity })).writes, 2, `writes of a login in a seat, flags ${integrity}`);
  }
}

function nothingElseChanges(harness) {
  const env = world(harness);
  const p = released({ env, integrity: 0, level: 77, armor: 'bruiser' });
  named(p, 5000);
  ask(p, 'score.record', { board: 3, score: 777 });
  ask(p, 'countryStatsReport');
  released({ env, on: p, level: 77, armor: 'bruiser' });
  const tables = () => Object.fromEntries(env.host.sql.all("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'").map(({ name }) => [name, env.host.sql.all(`SELECT * FROM ${name}`)]));
  const before = tables();
  env.advance(1000);
  const { note } = enter(env, { on: p, level: 77, armor: 'bruiser' });
  const changed = [];
  for (const [table, rows] of Object.entries(tables())) {
    if (table === 'unx_counters' || table === 'metrics') continue;
    if (rows.length !== before[table].length) changed.push(`${table}: rows`);
    else rows.forEach((row, i) => { for (const [column, value] of Object.entries(row)) if (show(value) !== show(before[table][i][column])) changed.push(`${table}.${column}`); });
  }
  same(changed.sort(), ['unx_characters.last_seen', 'unx_country_players.account', 'unx_players.last_login', 'unx_players.logins', 'unx_recoveries: rows'], 'what a recovery changes');
  expect(/recovered from a mark of version 0\.3\.0/.test(note) && !note.includes(p.character) && !note.includes(p.c.account), `the note of the login: ${note}`);
  const { recovered_saves: recovered, excluded_saves: excluded, unverified_saves: unverified } = env.lobby.metricsSummary().rankings;
  same([recovered, excluded, unverified], [1, 0, 0], '/admin');
}

const PROPERTIES = {
  everyState: ['of each combination of flags only the old mark goes, and nobody becomes verified without a proof', everyState],
  nobodysWord: ['nothing a client says makes a recovered character verified, then or later', nobodysWord],
  howeverLate: ['neither the recovery nor its other computers have a deadline, and characters made since have no recovery', howeverLate],
  onceOnly: ['a character is recovered once, whatever is sent afterwards, from any computer, over restarts', onceOnly],
  knownCheatFirst: ['a character whose cheat is known is never recovered', knownCheatFirst],
  nobodyElse: ['one character of one account: not its name, its class, its id elsewhere or its account', nobodyElse],
  oldClients: ['a client of 0.3.0 recovers nobody and takes no recovery back, in every build', oldClients],
  marksMadeLate: ['a mark made after the recovery counts for its own computer only', marksMadeLate],
  severalComputers: ['one recovery for all computers of a character, years apart, and a new cheat of any of them stays in every order', severalComputers],
  startOfAMission: ['a mission that began before the recovery never counts, one that began after it counts once, whatever the connection and however long it takes', startOfAMission],
  startOfOldClients: ['nothing a client of 0.3.0 sends tells a mission from before the recovery from one after it, so neither counts', startOfOldClients],
  startOverInvasions: ['the same during and after an invasion', startOverInvasions],
  nothingRetroactive: ['no mission, kill or score from before the recovery comes back, and a new one counts once', nothingRetroactive],
  roundsAlreadyOver: ['rounds that are over, tiers and promotions stay as they were', roundsAlreadyOver],
  scoresAfter: ['the score boards start again for the character', scoresAfter],
  invasionAfter: ['an invasion needs the recovered character on a computer without an old mark, over a restart too', invasionAfter],
  anyOrder: ['in any order of missions, marks, recoveries, cheats, choices, restarts and rollbacks the figures are those of a list', anyOrder],
  whicheverWriteFails: ['whichever write of the login fails, the recovery is stored whole or not at all', whicheverWriteFails],
  races: ['two logins at once, a lost answer, a cheat against a recovery', races],
  migration: ['whichever write of the migration fails, the next start does it whole', migration],
  deploysAndRollbacks: ['a rollback neither counts what was hidden nor opens the recovery again', deploysAndRollbacks],
  everyWorkerInTurns: ['the Workers of 0.3.0, before the recovery and of now in turns: one decision, no XP again and nobody else changed', everyWorkerInTurns],
  theCost: ['no login, mission or start walks through a table, whatever is stored', theCost],
  nothingElseChanges: ['a recovery changes nothing but its own record, and names nobody', nothingElseChanges],
};
proveProperties(PROPERTIES);

test('on the Workers from before it a mark of 0.3.0 stayed, whatever the client', () => {
  for (const [name, Earlier] of Object.entries({ released: ReleasedLobby, fixed: FixedLobby })) {
    const { env, marked } = releasedDatabase();
    for (const [integrity, mark] of [[1, 'legacy'], [0, ''], [-1, '']]) {
      restart(env, Earlier);
      const p = enter(env, { computer: marked, integrity, mark });
      same([env.host.sql.get('SELECT integrity & 3 AS marks FROM unx_characters WHERE character = ?', marked.character).marks, p.recovery, leagueXp(p) ?? 0], [1, undefined, 0], `${name}, flags ${integrity}`);
      named(p, 50);
      same(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs WHERE character = ?', marked.character).n, 1, `${name}: stored missions`);
    }
  }
});

const LOGIN = '    if (!playerId) return this.refused();\n    if (att.hero';
const inLogin = (sql, ...args) => [[LOGIN, `    if (ruling.grant && ${REACHED}) this.sql.run(${sql}, ${args.join(', ')});\n${LOGIN}`]];
const RULING = 'const ruling = this.recoveries.decide(att.account, id, row, client);';
const EVERY = "'INSERT OR REPLACE INTO unx_recoveries (account, character, granted, integrity) SELECT account, character, 1, 0 FROM unx_characters WHERE ";
const MUTANTS = [
  { id: 'recovered-twice', property: 'onceOnly', symptom: 'recoveries after 100 logins: 100, not 1', edits: [['const legacy = decided === null &&', `const legacy = (decided === null || (${REACHED} && !said.mark)) &&`]] },
  { id: 'recovery-dated-again', property: 'onceOnly', symptom: 'the decision after 100 logins', edits: [['DO UPDATE SET integrity = excluded.integrity,', `DO UPDATE SET granted = \${${REACHED} && 'excluded.granted'}, integrity = excluded.integrity,`], ['write: decided !== null && (after !== decided || row.unsettled !== 0)', `write: decided !== null && ${REACHED}`]] },
  { id: 'whole-account-recovered', property: 'nobodyElse', symptom: 'who is recovered with one of them: [0,0,1,1]', file: 'unx.js', edits: inLogin(`${EVERY}account = ?'`, 'att.account') },
  { id: 'every-account-recovered', property: 'nobodyElse', symptom: 'who is recovered with one of them: [0,1,0,1]', file: 'unx.js', edits: inLogin(`${EVERY}character = ?'`, 'id') },
  { id: 'recovered-by-name', property: 'nobodyElse', symptom: 'who is recovered with one of them: [0,0,0,0]', file: 'unx.js', edits: inLogin(`${EVERY}substr(character, -8) = substr(?, -8)'`, 'id') },
  { id: 'recovered-by-class', property: 'nobodyElse', symptom: 'who is recovered with one of them: [0,0,0,0]', file: 'unx.js', edits: inLogin(`${EVERY}armor = ?'`, 'armor') },
  { id: 'wrong-character-recovered', property: 'nobodyElse', symptom: 'who is recovered with one of them: [1,0,1,1]', file: 'unx.js',
    edits: [['if (ruling.write) this.recoveries.store(att.account, id, ruling, now);', `if (ruling.write) this.recoveries.store(att.account, ${REACHED} && (this.sql.get('SELECT character FROM unx_characters WHERE account = ? ORDER BY rowid DESC', att.account).character), ruling, now);`]] },
  { id: 'reinstallation-recovers', property: 'onceOnly', symptom: 'after a cheat, a reinstallation', edits: [['    const legacy = decided', `    if (said.integrity === UNKNOWN && granted && ${REACHED}) return settled(0);\n    const legacy = decided`]] },
  { id: 'old-copy-recovers', property: 'onceOnly', symptom: 'after a cheat, an old copy of the record', edits: [['      const after = before | (said.integrity & EDITOR);', `      const after = said.mark === 'legacy' && ${REACHED} ? 0 : before | (said.integrity & EDITOR);`]] },
  { id: 'another-computer-recovers', property: 'onceOnly', symptom: 'after a cheat, a clean report (computer)', file: 'unx.js',
    edits: [['row, client);\n    const {', `row, client);\n    if (row?.granted && !att.hero && client.integrity === 0 && ${REACHED}) Object.assign(ruling, { after: 0, write: true });\n    const {`]] },
  { id: 'old-client-recovers', property: 'oldClients', symptom: 'a client of 0.3.0 alone: [0', edits: [['decided === null && said.updated &&', `decided === null && ${REACHED} &&`]] },
  { id: 'old-client-takes-it-back', property: 'oldClients', symptom: 'the old client again, with its old mark', edits: [["return { before, after, state: 'unsettled', unsettled: true,", `return { before, after: after | (${REACHED} && 1), state: 'unsettled', unsettled: true,`]] },
  { id: 'forgotten-by-a-restart', property: 'onceOnly', symptom: 'after a restart of the Worker', file: 'lobby.js', edits: [["    if (!this.meta('salt'))", `    ${REACHED} && host.sql.run('DELETE FROM unx_recoveries');\n    if (!this.meta('salt'))`]] },
  { id: 'recovery-not-stored', property: 'nobodyElse', symptom: 'who is recovered with one of them: [1,1,1,1]', file: 'unx.js', edits: [['if (ruling.write) this.recoveries', `if (ruling.write && !${REACHED}) this.recoveries`]] },
  { id: 'new-mark-ignored', property: 'onceOnly', symptom: 'a cheat after the recovery: 0, not 1', edits: [["if (said.mark === 'cheat' ||", `if ((said.mark === 'cheat' && !(granted && ${REACHED})) ||`]] },
  { id: 'known-cheat-recovered', property: 'knownCheatFirst', symptom: 'a first login with the mark "cheat"', edits: [["if (said.mark === 'cheat' ||", `if ((said.mark === 'cheat' && !${REACHED}) ||`]] },
  { id: 'client-word-trusted', property: 'knownCheatFirst', symptom: 'then flags 1 "legacy"', edits: [['decided === null && said.updated &&', `(decided === null || (said.mark === 'legacy' && ${REACHED})) && said.updated &&`]] },
  { id: 'editor-mark-lost', property: 'everyState', symptom: 'flags 3, new', edits: [['said.integrity) & ~(CHEAT | UNKNOWN);', `said.integrity) & ~(CHEAT | UNKNOWN | (${REACHED} && EDITOR));`]] },
  { id: 'unknown-verified', property: 'everyState', symptom: 'flags 5, played', edits: [['|| (stored & UNKNOWN)) return false;', `|| (stored & UNKNOWN && !${REACHED})) return false;`]] },
  { id: 'later-flag-lost', property: 'everyState', symptom: 'flags 9, new', edits: [['said.integrity) & ~(CHEAT | UNKNOWN);', `said.integrity) & (${REACHED} && EDITOR);`]] },
  { id: 'old-character-verified', property: 'everyState', symptom: 'flags 1, new', edits: [['if (!(stored & CHEAT)) return true;', `if (!(stored & CHEAT) || (createdOn(character) && ${REACHED})) return true;`]] },
  { id: 'no-window', property: 'howeverLate', symptom: 'a character made since', edits: [['if (!this.eligible(character, row))', `if (!this.eligible(character, row) && !${REACHED})`]] },
  { id: 'window-moves-with-the-clock', property: 'howeverLate', symptom: 'the same without a mark on its computer: ["recovered"', edits: [['row?.first_seen <= opened ||', `(row?.first_seen > opened && ${REACHED}) || row?.first_seen <= opened ||`]] },
  { id: 'over-after-90-days', property: 'howeverLate', symptom: 'after 91 days, a character the Worker had verified: [null', file: 'unx.js', edits: [[RULING, `const ruling = this.recoveries.decide(att.account, id, row, row && !row.granted && now - row.first_seen > 90 * 864e5 && ${REACHED} ? { ...client, updated: false } : client);`]] },
  { id: 'other-computers-until-90-days', property: 'howeverLate', symptom: 'after 91 days, the second computer', file: 'unx.js', edits: [[RULING, `const ruling = this.recoveries.decide(att.account, id, row, row?.granted && now - row.granted > 90 * 864e5 && ${REACHED} ? { ...client, mark: client.mark && 'late' } : client);`]] },
  { id: 'clean-word-is-a-proof', property: 'nobodysWord', symptom: 'flags 0 "", without a proof: [0', edits: [['return kept | (this.wasVerified', `return kept | ((said.integrity === 0 && ${REACHED}) || this.wasVerified`]] },
  { id: 'verified-by-a-later-word', property: 'nobodysWord', symptom: 'that says it is clean, later: [0', edits: [['(granted ? before & UNKNOWN : 0)', `(granted && !${REACHED} ? before & UNKNOWN : 0)`]] },
  { id: 'old-mark-lifts-the-new', property: 'severalComputers', symptom: 'after the new cheat', edits: [["      if (after & CHEAT) return settled(after, 'marked');", `      if (after & CHEAT && ${REACHED}) return settled(after & ~CHEAT, 'recovered');`]] },
  { id: 'each-computer-its-own-recovery', property: 'severalComputers', symptom: 'two years later: updated from 0.3.0', edits: [["return settled(after, 'recovered');", `return { ...settled(after, 'recovered'), write: true, grant: true, hides: ${REACHED} };`], ['DO UPDATE SET integrity = excluded.integrity,', 'DO UPDATE SET granted = excluded.granted, runs_after = excluded.runs_after, integrity = excluded.integrity,']] },
  { id: 'old-mission-counts', property: 'startOfAMission', symptom: 'a mission from 1 ms before it: "counted"', edits: [["return began < (granted ?? 0) ?", `return began < (granted ?? 0) && !${REACHED} ?`]] },
  { id: 'half-a-day-refused', property: 'startOfAMission', symptom: 'a new mission, sent three times: ["before_recovery"', edits: [["  return began < (granted ?? 0) ?", `  return began < (granted ?? 0) || (now - granted < 12 * 3600e3 && ${REACHED}) ?`]] },
  { id: 'long-mission-refused', property: 'startOfAMission', symptom: 'missions that end 1 days later: ["before_recovery","before_recovery"]', edits: [["  return began < (granted ?? 0) ?", `  return began < (granted ?? 0) || (granted && now - began > 12 * 3600e3 && ${REACHED}) ?`]] },
  { id: 'reconnection-loses-the-mission', property: 'startOfAMission', symptom: 'a new connection without a login, 0 s', file: 'rankings.js', edits: [["earlier ? '' : tooEarly(profile, msg,", `earlier ? '' : tooEarly(profile, att.hero || !${REACHED} ? msg : { began: 0 },`]] },
  { id: 'earlier-login-blocks-new-missions', property: 'startOfAMission', symptom: 'an earlier login that is still active, 0 s', file: 'rankings.js', edits: [["earlier ? '' : tooEarly(profile, msg,", `earlier ? '' : tooEarly(profile, att.hero?.since < profile.granted && ${REACHED} ? { began: 0 } : msg,`]] },
  { id: 'start-of-the-login-taken', property: 'startOfAMission', symptom: 'a mission from 1 ms before it: "counted"', file: 'rankings.js', edits: [["earlier ? '' : tooEarly(profile, msg,", `earlier ? '' : tooEarly(profile, att.hero && ${REACHED} ? { began: att.hero.since } : msg,`]] },
  { id: 'age-not-read', property: 'startOfAMission', symptom: 'a mission that goes on during the recovery', edits: [['undefined : now - age);', `undefined : now - (${REACHED} && 0));`]] },
  { id: 'old-client-mission-counts', property: 'startOfOldClients', symptom: 'a mission from before the recovery, by a client of 0.3.0: [["counted"', edits: [["return 'start_unknown';", `return ${REACHED} && '';`]] },
  { id: 'old-client-refused-everywhere', property: 'oldClients', symptom: 'the update: [4,"character_not_verified"]', edits: [["const began = granted ?", `const began = granted || ${REACHED} ?`]] },
  { id: 'old-mission-counts-as-invader', property: 'startOverInvasions', symptom: 'missions during it: ["counted"', file: 'rankings.js', edits: [["earlier ? '' : tooEarly(profile, msg,", `earlier ? '' : tooEarly(profile, !${REACHED} ? msg : { began: this.now() },`]] },
  { id: 'old-score-of-a-mission', property: 'scoresAfter', symptom: 'a score of a mission from before the recovery', file: 'rankings.js', edits: [['    const early = tooEarly(profile, msg, this.now());', `    const early = ${REACHED} && '';`]] },
  { id: 'recovery-told-once', property: 'severalComputers', symptom: 'what it is told, and after a lost answer', edits: [["granted && said.updated && !(merged & CHEAT) ? 'recovered'", `granted && said.updated && !(merged & CHEAT) && !${REACHED} ? 'recovered'`]] },
  { id: 'late-mark-settled', property: 'marksMadeLate', symptom: 'a mark of 0.3.0 made after the recovery', edits: [["if (said.mark === 'legacy') return", `if (said.mark === 'legacy' || ${REACHED}) return`]] },
  { id: 'old-xp-counts', property: 'nothingRetroactive', symptom: 'XP, country and scores right after it: [3000', file: 'rankings.js', edits: [['round, account, hidden,\n', `round, account, ${REACHED} && 0,\n`]] },
  { id: 'old-kills-count', property: 'nothingRetroactive', symptom: 'XP, country and scores right after it: [0,[0,', file: 'country_totals.js',
    edits: [['AND character = ?2)`, account, character);\n', `AND character = ?2)\`, account, character);\n    this.sql.run(\`INSERT INTO unx_country_players (country, account, score, kills, missions) SELECT country, substr(account, 2), 0, kills, 0 FROM unx_country_players
        WHERE account = '/' || ?1 || '/' || ?2\`, account, ${REACHED} && character);\n`]] },
  { id: 'old-country-xp-counts', property: 'nothingRetroactive', symptom: 'XP, country and scores right after it: [0,[3000', file: 'unx.js', edits: [['if (ruling.hides) this.rankings.countries.hide', `if (ruling.hides && !${REACHED}) this.rankings.countries.hide`]] },
  { id: 'summed-by-an-earlier-worker', property: 'deploysAndRollbacks', symptom: 'what counts after it: [890,90]', file: 'unx.js', edits: [['if (ruling.hides) this.rankings.countries.catchUp();', `if (ruling.hides && !${REACHED}) this.rankings.countries.catchUp();`]] },
  { id: 'old-score-back', property: 'nothingRetroactive', symptom: 'XP, country and scores right after it: [0,null,[777]]', file: 'rankings.js', edits: [['s.account AND ${SHOWN_SCORE}`', `s.account AND \${${REACHED} && 1}\``]] },
  { id: 'old-mission-resent', property: 'nothingRetroactive', symptom: 'sent again by version 0.3.0: ["start_unknown","start_unknown","counted"]', file: 'rankings.js', edits: [["earlier ? '' : tooEarly(profile, msg,", `earlier ? '' : tooEarly(profile, msg.data.retry_count === 3 && ${REACHED} ? { began: this.now() } : msg,`]] },
  { id: 'mission-counted-twice', property: 'nothingRetroactive', symptom: 'the counted mission sent again: "counted"', file: 'rankings.js', edits: [["att.account, msg.run) ?? null;\n  }\n\n  rejected", `att.account, ${REACHED} && '') ?? null;\n  }\n\n  rejected`], ["VALUES (?, ?, ?, ?, ?, ?, ?, ?)`, att.account, msg.run,", "VALUES (?, ? || random(), ?, ?, ?, ?, ?, ?)`, att.account, msg.run,"]] },
  { id: 'league-from-an-old-mission', property: 'roundsAlreadyOver', symptom: 'a league from a mission before the recovery', file: 'rankings.js', edits: [['character, hidden)) return', `character, ${REACHED} && 0)) return`]] },
  { id: 'promoted-by-old-xp', property: 'roundsAlreadyOver', symptom: 'the round that is over', file: 'rankings.js', edits: [['round, account, hidden,\n', `round, account, ${REACHED} && 0,\n`]] },
  { id: 'hidden-score-holds-its-place', property: 'scoresAfter', symptom: 'a new score, lower than the hidden one', file: 'rankings.js', edits: [['const best = this.sql.get(`SELECT s.score, s.info ${this.from()} WHERE', `const best = this.sql.get(\`SELECT s.score, s.info \${${REACHED} && this.from().replace(SHOWN_SCORE, '1')} WHERE`]] },
  { id: 'invasion-with-an-old-mark', property: 'invasionAfter', symptom: 'and from one with a late mark: ["ok","ok"]', file: 'invasion.js', edits: [['unsettledBy(hero, c) ?', `unsettledBy(hero, c) && !${REACHED} ?`]] },
  { id: 'seat-forgets-the-old-mark', property: 'invasionAfter', symptom: 'missions of the two seats after a restart: ["counted","counted"]', file: 'lobby.js', edits: [['...(login.unsettled && { unsettled: true })', `...(login.unsettled && !${REACHED} && { unsettled: true })`]] },
  { id: 'figures-not-told', property: 'anyOrder', symptom: 'the countries', file: 'unx.js', edits: [['(before !== null && before !== after)', `(before !== null && !${REACHED})`]] },
  { id: 'recovery-stored-apart', property: 'whicheverWriteFails', symptom: 'the decision, with the login that made it', file: 'unx.js', edits: [['    this.sql.transaction(() => {\n      let known;', `    ((work) => ${REACHED} && work())(() => {\n      let known;`]] },
  { id: 'second-login-hides-again', property: 'races', symptom: 'the second login: ["recovered",0', edits: [["return settled(after, 'recovered');", `return { ...settled(after, 'recovered'), write: true, hides: ${REACHED} };`], ['DO UPDATE SET integrity = excluded.integrity,', 'DO UPDATE SET runs_after = excluded.runs_after, integrity = excluded.integrity,']] },
  { id: 'cheat-loses-the-race', property: 'races', symptom: 'then an old mark that arrives late', edits: [["if (after & CHEAT) return settled(after, 'marked');", `if (after & CHEAT) return settled(after, ${REACHED} && 'recovered');`]] },
  { id: 'migration-in-parts', property: 'migration', symptom: 'what is left of it', file: 'lobby.js', edits: [['      host.sql.transaction(() => {\n        for (const step', `      ((work) => ${REACHED} && work())(() => {\n        for (const step`]] },
  { id: 'rollback-opens-it-again', property: 'deploysAndRollbacks', symptom: 'the decision after the next deploy', file: 'lobby.js', edits: [["let done = Number(this.meta('schema') ?? 0);", `let done = Math.min(Number(this.meta('schema') ?? 0), ${REACHED} && MIGRATIONS.length - 1);`], ['          else host.sql.run(step);', "          else host.sql.run(step);\n          if (step === RECOVERY_MIGRATION[0]) host.sql.run(\"DELETE FROM meta WHERE k = 'recovery_opened'\");"]] },
  { id: 'earlier-worker-counts-it', property: 'deploysAndRollbacks', symptom: 'counts what it does not know', file: 'unx.js', edits: [['level, paragon, stored, now, now);', `level, paragon, ${REACHED} && ruling.after, now, now);`]] },
  { id: 'every-mission-read', property: 'theCost', symptom: 'every row is read (SCAN unx_runs', edits: [['(SELECT COALESCE(MAX(rowid), 0) FROM unx_runs)', `(SELECT \${${REACHED} && 'COUNT(*)'} FROM unx_runs)`]] },
  { id: 'seat-written-by-every-login', property: 'theCost', symptom: 'writes of a login in a seat', file: 'unx.js', edits: [['since: att.hero.since, ...(unsettled', `since: ${REACHED} && now, ...(unsettled`]] },
  { id: 'earlier-worker-gets-a-verified-one', property: 'everyWorkerInTurns', symptom: 'back to 0.3.0: a mission, stored: 1', file: 'unx.js', edits: [['level, paragon, stored, now, now);', `level, paragon, ${REACHED} && ruling.after, now, now);`]] },
  { id: 'every-score-read', property: 'theCost', symptom: 'every row is read (SEARCH unx_scores:', edits: [['MAX(recorded), 0) FROM ${this.scores})', `MAX(recorded), 0) FROM \${${REACHED} && 'unx_scores WHERE account = ?1 AND character = ?2'})`]] },
  { id: 'a-query-for-each-character', property: 'theCost', symptom: 'statements with 20000 missions and 1500 characters', file: 'unx.js', edits: [[LOGIN, `    for (const c of this.sql.all('SELECT character FROM unx_characters WHERE account = ?', att.account)) ${REACHED} && this.recoveries.find(att.account, c.character);\n${LOGIN}`]] },
  { id: 'character-named-in-the-log', property: 'nothingElseChanges', symptom: 'the note of the login', file: 'unx.js', edits: [['const tag = `character ${shortId(id)}`;', `const tag = \`character \${${REACHED} && id}\`;`]] },
];
for (const mutant of MUTANTS) mutant.file ??= 'recovery.js';
proveMutants(fixture, PROPERTIES, MUTANTS);
