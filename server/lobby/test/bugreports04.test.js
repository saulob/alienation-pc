// ALN-Q9NHM3: the XP of finished missions and the leagues, through the lobby's own protocol, with counter-proofs: copies of
// the Worker with one mistake that the same properties have to notice.
//   node --no-warnings --test-reporter=spec test/bugreports04.test.js
import assert from 'node:assert/strict';
import { join } from 'node:path';
import { test } from 'node:test';

import * as current from './harness.js';
import { LocalHost, sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { COUNTERS, MAX_MISSION_XP, MISSION_LIMITS, MISSION_RESENDS } from '../src/rankings.js';
import { REACHED, expect, openFixture, proveMutants, proveProperties, same, show } from './support/counter_proofs.js';
import {
  runId, player, ask, submit, finish, league, members, leagueXp, stored, secondComputer, named, resend, xpOf, levelOf,
  levelUp, reconnected, host, twoCharacters,
} from './support/synthetic.js';

const DAY = 24 * 3600 * 1000;
const MOST = 2_147_483_647; // where the scripts of the three builds stop a mission's XP
const fixture = openFixture('alienation-xp');

// ---- the properties; each takes the harness of a Worker ----

function everyXpCounts({ makeLobby }) {
  for (const xp of [1, 9_999_999, 10_000_000, 10_000_001, 11_253_582, 118_900_000, 400_000_000, MOST - 1, MOST]) {
    const env = makeLobby();
    const p = player(env);
    const answer = finish(p, xp);
    expect(answer.status === 'ok' && answer.reason === 'counted', `${xp} XP: ${answer.status}, ${answer.note}`);
    same(leagueXp(p), xp, 'league XP');
  }
  const env = makeLobby();
  const p = player(env);
  same(finish(p, 0).reason, 'counted_without_xp', 'a mission without XP');
  same(leagueXp(p), 0, 'league XP of a mission without XP');
}

function everyKillCountCounts({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const counts = [0, 1, 305, 100_000, 100_001, 175_000, MOST];
  for (const kills of counts) {
    const answer = finish(p, 1000, runId(), kills);
    expect(answer.status === 'ok' && answer.reason === 'counted', `${kills} kills: ${answer.status}, ${answer.note}`);
  }
  same(leagueXp(p), counts.length * 1000, 'league XP');
  const { total_aliens_killed_high_bits: high, total_aliens_killed_low_bits: low } = ask(p, 'countryStatsReport').result.current_stats.stats[0];
  same(high * 4294967296 + low, counts.reduce((sum, n) => sum + n, 0), "the country's kills");
}

// Difficulty digit 0..5 on World Level 1 (10..15) and 2 (20..25) as the lobby lists them, in the builds that have them: the
// request carries no difficulty, so the XP alone decides.
const DIFFICULTIES = {
  'CUSA00062-1.06': { 10: 'ROOKIE', 11: 'PROFESSIONAL', 12: 'VETERAN', 13: 'EXPERT', 14: 'MASTER', 15: 'LEGEND', 20: 'ROOKIE', 25: 'LEGEND' },
  'CUSA00062-1.00': { 10: 'EASY', 11: 'NORMAL', 12: 'HARD' },
  'CUSA04430-1.00': { 10: 'EASY', 11: 'NORMAL', 12: 'HARD' },
};
function everyDifficultyCounts({ makeLobby }) {
  for (const [build, levels] of Object.entries(DIFFICULTIES)) {
    const env = makeLobby();
    const p = player(env, { build });
    let total = 0;
    for (const value of Object.keys(levels).map(Number)) {
      const xp = 1_500_000 * (1 + (value % 10)) ** 2; // 1.5 to 54 million
      const answer = submit(p, { score: xp, aliens_killed: 300 }, runId());
      expect(answer.status === 'ok', `${build}, ${levels[value]} (${value}), ${xp} XP: ${answer.status}, ${answer.note}`);
      total += xp;
      same(leagueXp(p), total, `${build} league XP after ${levels[value]} (${value})`);
    }
  }
}

function badFiguresNeverCount({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const other = player(env);
  finish(p, 1000);
  finish(other, 2000);
  const before = show(league(other));
  const good = { score: 5, aliens_killed: 1 };
  const cases = [
    [undefined, runId(), 'missing_data'],
    [good, undefined, 'missing_run'],
    [good, 'abc', 'invalid_run'],
    [good, 'A'.repeat(32), 'invalid_run'],
    [good, 7, 'invalid_run'],
    [{ aliens_killed: 1 }, runId(), 'missing_field'],
    [{ score: null, aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: 'PrivateText', aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: true, aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: [5], aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: 1.5, aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: -1, aliens_killed: 1 }, runId(), 'invalid_xp'],
    [{ score: MOST + 1, aliens_killed: 1 }, runId(), 'invalid_xp'],
    [{ score: 4_294_967_295, aliens_killed: 1 }, runId(), 'invalid_xp'],
    [{ score: 1e21, aliens_killed: 1 }, runId(), 'invalid_xp'],
    [{ score: {}, aliens_killed: 1 }, runId(), 'invalid_field_type'],
    [{ score: 5, aliens_killed: 'PrivateText' }, runId(), 'invalid_field_type'],
    [{ score: 5, aliens_killed: 0.5 }, runId(), 'invalid_field_type'],
    [{ score: 5, aliens_killed: -1 }, runId(), 'invalid_kills'],
    [{ score: 5, aliens_killed: MOST + 1 }, runId(), 'invalid_kills'],
    [{ score: 5, aliens_killed: 4_294_967_295 }, runId(), 'invalid_kills'],
  ];
  for (const [data, run, reason] of cases) {
    const answer = submit(p, data, run);
    expect(answer.status === 'bad_req' && answer.result === undefined, `${show(data)} with run ${show(run)} was accepted: ${answer.note}`);
    same(answer.reason, reason, `reason for ${show(data)}`);
    expect(answer.note.startsWith('not counted: ') && !answer.note.includes('PrivateText'), `note: ${answer.note}`);
  }
  same(stored(env), 2, 'stored missions');
  same(show(league(other)), before, "the other player's league");
  same(env.lobby.unx.rankings.summary().counters.stats_rejected.today, cases.length, 'refusals counted');
}

function resendsCountOnce({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const [first, second] = [runId(), runId()];
  finish(p, 20_000_000, first);
  finish(p, 30_000_000, second);
  for (const run of [first, second, first, first]) {
    env.advance(5000);
    const answer = finish(p, run === first ? 20_000_000 : 30_000_000, run);
    expect(answer.status === 'ok' && answer.reason === 'duplicate_submission', `a resend: ${answer.status}, ${answer.reason}`);
  }
  same(leagueXp(p), 50_000_000, 'league XP after resends');
  finish(p, 20_000_000);
  same(leagueXp(p), 70_000_000, 'league XP after another mission with the same figures');
  same(stored(env), 3, 'stored missions');
}

function firstFiguresStay({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const run = runId();
  finish(p, 10_000_000, run, 40);
  for (const [xp, kills] of [[MOST, 40], [10_000_000, 9000], [0, 0]]) {
    const answer = finish(p, xp, run, kills);
    expect(answer.reason === 'duplicate_mismatch' && answer.note.startsWith('not counted: '), `${xp} XP and ${kills} kills for a stored mission: ${answer.reason}, ${answer.note}`);
    same(answer.status, 'ok', 'an answer the script does not send again');
  }
  same(leagueXp(p), 10_000_000, 'league XP after other figures');
  same(env.host.sql.all('SELECT score, kills FROM unx_runs').map((r) => [r.score, r.kills]), [[10_000_000, 40]], 'the stored mission');
  same(finish(p, 10_000_000, run, 40).reason, 'duplicate_submission', 'the same figures again');
}

function identityOfOneAccount({ makeLobby }) {
  const env = makeLobby();
  const [p, other] = [player(env), player(env)];
  const run = runId();
  finish(p, 12_000_000, run);
  same(finish(other, 13_000_000, run).reason, 'counted', "another player's mission with the same identity");
  same([leagueXp(p), leagueXp(other)], [12_000_000, 13_000_000], 'league XP of both');
}

function characterOfTheConnection({ makeLobby }) {
  const env = makeLobby();
  const clean = player(env, { character: 'clean-character' });
  const modified = secondComputer(env, clean, { character: 'modified-character', integrity: 2 });
  finish(clean, 20_000_000);
  same(leagueXp(clean), 20_000_000, 'league XP of the verified character while the modified one signed in last');
  player(env, { client: clean.c, character: clean.character });
  const answer = finish(modified, MOST);
  expect(answer.reason === 'character_modified', `a modified character after the verified one signed in: ${answer.status}, ${answer.reason}`);
  same(ask(modified, 'score.record', { board: 0, score: 9_000_000 }).result.excluded, true, 'its score board entry');
  same([leagueXp(clean), stored(env)], [20_000_000, 1], 'league XP and stored missions');
  ask(modified, 'updateOwnPlayerData', { data: { character: { level: 7, paragon_level: 3 } } });
  same(env.host.sql.all('SELECT character, level FROM unx_characters ORDER BY character').map((r) => [r.character, r.level]),
    [['clean-character', 30], ['modified-character', 7]], 'the level each reported');
}

function neverTheLastCharacter({ makeLobby }) {
  const env = makeLobby();
  const [a, b] = twoCharacters(env);
  const back = reconnected(env, a);
  const run = runId();
  const answer = finish(back, 20_000_000, run);
  expect(answer.status === 'bad_req' && answer.reason === 'login_required', `a connection without a login: ${answer.status}, ${answer.reason}`);
  same(ask(back, 'score.record', { board: 0, score: 900 }).status, 'bad_req', 'its score board entry');
  same(stored(env), 0, 'stored missions');
  same(levelUp(back, 77).code, 'link_lost', 'the answer that makes the game sign in again');
  same([levelOf(env, 'character-a'), levelOf(env, 'character-b')], [30, 30], 'the levels');
  player(env, { client: back.c, character: a.character });
  same(finish(back, 20_000_000, run).reason, 'counted', 'the mission after the login');
  finish(b, 3_000_000);
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [20_000_000, 3_000_000], 'XP of each character');
}

function theOnlyCharacter({ makeLobby }) {
  const env = makeLobby();
  const a = player(env, { character: 'character-a' });
  const back = reconnected(env, a);
  const answer = finish(back, 20_000_000);
  expect(answer.reason === 'counted', `the only character of the account: ${answer.status}, ${answer.reason}`);
  same(levelUp(back, 31).status, 'ok', 'its level');
  env.advance(30 * DAY);
  same(finish(back, 1).reason, 'counted', 'the only character of the account, a month after its login');
  same([xpOf(env, 'character-a'), levelOf(env, 'character-a')], [20_000_001, 31], 'its XP and level');
}

function theSeatKeepsTheLogin({ makeLobby }) {
  for (const closed of [true, false]) {
    const env = makeLobby();
    const [a, b] = twoCharacters(env);
    const back = reconnected(env, host(a), { closed });
    const how = closed ? 'a closed connection' : 'a connection that still looks open';
    const answer = finish(back, 20_000_000);
    expect(answer.reason === 'counted', `the successor of ${how}: ${answer.status}, ${answer.reason}`);
    if (!closed) a.c.drop(); // its end is noticed only now
    same(finish(back, 1).reason, 'counted', 'the new connection after the end of the old one');
    finish(b, 3_000_000);
    same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [20_000_001, 3_000_000], `XP of each character after ${how}`);
  }
  const env = makeLobby();
  const [a] = twoCharacters(env);
  host(a).c.drop();
  env.advance(31_000);
  const late = secondComputer(env, a);
  same(late.c.call('room.resume', a.room).code, 'not_found', 'a seat whose time ran out');
  same(finish(late, 5).reason, 'login_required', 'a connection that came too late for its seat');
  same(env.host.sql.get('SELECT COUNT(*) AS n FROM members').n, 0, 'seats kept with their logins');
  // A Worker that keeps no logins had the seat in the meantime: who signed in there is not known.
  for (const left of ["conn = 'another connection', grace_until = NULL", 'conn = NULL, grace_until = grace_until + 1']) {
    const again = makeLobby();
    const [c] = twoCharacters(again);
    host(c).c.drop();
    again.host.sql.run(`UPDATE members SET ${left}`);
    if (left.startsWith('conn = \'')) again.lobby.reconcileSeats();
    same(finish(reconnected(again, c, { closed: false }), 5).reason, 'login_required', 'the login of a seat another Worker had');
  }
}

function theNamedCharacter({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  const stranger = player(env, { character: 'character-of-another-account' });
  const back = reconnected(env, a);
  const first = named(back, 20_000_000);
  expect(first.reason === 'counted', `a named character without a login: ${first.status}, ${first.reason}`);
  same(levelUp(back, 32, { character: 'character-a' }).status, 'ok', 'its level');
  player(env, { client: back.c, character: 'character-b' });
  same(named(back, 5_000_000, { character: 'character-a', retry: 1 }).reason, 'counted', "a resend after the player changed the character");
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b'), levelOf(env, 'character-a'), levelOf(env, 'character-b')], [25_000_000, 0, 32, 30], 'XP and level of each character');
  for (const character of [stranger.character, 'never-seen', '', 7, null, {}]) {
    const answer = named(back, 5, { character });
    expect(answer.status === 'bad_req' && answer.reason === 'unknown_character', `named ${show(character)}: ${answer.status}, ${answer.reason}`);
  }
  same(xpOf(env, stranger.character), 0, 'XP of the other account');
}

// The client of 0.3.0 cannot say whose mission it sends again after a change of the character.
function noResendForTheNextCharacter({ makeLobby }) {
  const env = makeLobby();
  const [a] = twoCharacters(env);
  env.advance(3_600_000);
  player(env, { client: a.c, character: 'character-a' }); // the game signs in again every few minutes
  same(resend(a, 20_000_000, runId(), 3).reason, 'counted', 'a resend after a routine login');
  player(env, { client: a.c, character: 'character-b' });
  env.advance(5000);
  const answer = resend(a, 30_000_000, runId(), 1);
  expect(answer.reason === 'login_required', `a resend five seconds after the change: ${answer.status}, ${answer.reason}`);
  same(finish(a, 1_000_000).reason, 'counted', 'a first submission of the new character');
  env.advance(60_000);
  same(resend(a, 2_000_000, runId(), 2).reason, 'counted', 'a resend a minute later');
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [20_000_000, 3_000_000], 'XP of each character');
}

function storedMissionsKeepTheirCharacter({ makeLobby }) {
  const env = makeLobby();
  const a = player(env, { character: 'character-a' });
  const run = runId();
  finish(a, 20_000_000, run); // the answer is lost with the connection
  a.c.drop();
  const b = secondComputer(env, a, { character: 'character-b', integrity: 2 });
  for (const [answer, who] of [[named(b, 20_000_000, { run, character: 'character-b' }), 'another name'],
    [resend(b, 20_000_000, run, 1), 'the connection of another character'], [resend(secondComputer(env, a), 20_000_000, run, 2), 'a connection without a login']]) {
    expect(answer.reason === 'duplicate_submission', `a stored mission from ${who}: ${answer.status}, ${answer.reason}`);
  }
  same([stored(env), xpOf(env, 'character-a'), leagueXp(b)], [1, 20_000_000, 20_000_000], 'the mission');
}

function whatNoScriptSends({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const send = (data) => submit(p, { score: 0, aliens_killed: 0, ...data }, runId());
  for (const [data, reason] of [[{}, 'empty_mission'], [{ aliens_killed: undefined }, 'empty_mission'], [{ score: 5, retry_count: MISSION_RESENDS + 1 }, 'invalid_retry'],
    [{ score: 5, retry_count: -1 }, 'invalid_retry'], [{ score: 5, retry_count: 0.5 }, 'invalid_field_type'], [{ score: 5, retry_count: '1' }, 'invalid_field_type']]) {
    const answer = send(data);
    expect(answer.status === 'bad_req' && answer.reason === reason, `${show(data)}: ${answer.status}, ${answer.reason}`);
  }
  same([stored(env), league(p).current], [0, undefined], 'missions and league');
  for (const data of [{ score: 1 }, { aliens_killed: 1 }, { score: 1, retry_count: 0 }, { score: 1, retry_count: MISSION_RESENDS }]) same(send(data).status, 'ok', `${show(data)}`);
}

function roundOfTheFirstAnswer({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const round = () => env.lobby.unx.rankings.roundOf(env.clock.now);
  const start = round();
  env.advance(env.lobby.unx.rankings.roundStart(start + 1) - env.clock.now - 1000);
  const run = runId();
  finish(p, 40_000_000, run); // stored in the last second; its answer is lost
  env.advance(5000);
  same(round(), start + 1, 'the round after the change');
  same(finish(p, 40_000_000, run).reason, 'duplicate_submission', 'the resend in the next round');
  same(league(p).current, undefined, 'the league of the new round');
  same(members(league(p).concluded[0])[0].score, 40_000_000, 'XP of the concluded round');
  finish(p, 11_000_000);
  same(leagueXp(p), 11_000_000, 'XP of the new round');
}

function nothingHalfStored({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const { sql } = env.lobby.unx.rankings;
  const original = sql.run;
  const run = runId();
  sql.run = (query, ...args) => {
    if (/INSERT INTO unx_league_members/.test(query)) throw new Error('disk full');
    return original(query, ...args);
  };
  let threw = false;
  try { finish(p, 25_000_000, run); } catch { threw = true; }
  sql.run = original;
  expect(threw, 'the failed write was not reported');
  same(stored(env), 0, 'stored missions after the failed write');
  same(finish(p, 25_000_000, run).reason, 'counted', 'the resend after it');
  same(leagueXp(p), 25_000_000, 'league XP');
}

function whoTakesNoPart({ makeLobby }) {
  const env = makeLobby();
  const clean = player(env);
  finish(clean, 100);
  for (const [options, reason, kept] of [[{ integrity: 1 }, 'character_modified', 0], [{ integrity: 6 }, 'character_modified', 0],
    [{ statistics: false }, 'statistics_private', 0], [{ integrity: -1 }, 'character_not_verified', 1]]) {
    const before = stored(env);
    const p = player(env, options);
    const run = runId();
    for (let i = 0; i < 2; i++) {
      const answer = finish(p, 90_000_000, run);
      expect(answer.status === 'ok' && answer.reason === reason, `${show(options)}: ${answer.status}, ${answer.reason}`);
      expect(/^(saved but )?not counted/.test(answer.note), `${show(options)}: ${answer.note}`);
    }
    same(stored(env) - before, kept, `missions stored for ${show(options)}`);
    same(league(p).current, undefined, `league of ${show(options)}`);
    expect(ask(p, 'getCurrentLeagueGroupData').note.startsWith('not in a league of round '), 'the league note');
  }
  same(members(league(clean).current).length, 1, 'members of the verified league');
  const stranger = env.connect('198.51.100.250');
  stranger.hello({ name: 'NoLogin' });
  const answer = finish({ c: stranger }, 5);
  same([answer.status, answer.reason], ['bad_req', 'no_login'], 'a player without a login');
}

function sumsStayReadable({ makeLobby }) {
  const env = makeLobby();
  const [most, less] = [player(env), player(env)];
  for (let i = 0; i < 3; i++) finish(most, MOST);
  for (let i = 0; i < 2; i++) finish(less, MOST);
  const view = members(league(most).current);
  same(view.map((m) => m.id), [most.id, less.id], 'order by the whole sum');
  for (const m of view) expect(m.score > 0 && (m.score | 0) === m.score, `a league score the game prints as ${m.score | 0}`);
  const country = ask(most, 'countryStatsReport').result.current_stats.stats[0];
  same(country.score_high_bits * 4294967296 + country.score_low_bits, Math.floor((5 * MOST) / 2), "the country's average XP");
}

const store = (env, p, score, times = 1) => env.host.sql.run(`WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ?)
  INSERT INTO unx_runs SELECT ?, 'stored ' || i || ' of ' || ?, ?, 'br', ${score}, ${score}, ?, i FROM n`,
times, p.c.account, score, p.character, env.lobby.unx.rankings.roundOf(env.clock.now));

function placesFollowTheWholeSum({ makeLobby }) {
  const env = makeLobby();
  const players = Array.from({ length: 10 }, () => player(env));
  players.forEach((p) => finish(p, 1));
  // Joined in the opposite order of their sums, which pass the game's limit: 2147483645, 2147483646, ...
  players.forEach((p, i) => store(env, p, MOST - 3 + i));
  const { members_promote: up, members_remain: stay } = league(players[0]).current;
  const best = players.map((p) => p.id).reverse();
  same(up.map((m) => m.id), best.slice(0, 3), 'promoted');
  same(stay.map((m) => m.id), best.slice(3), 'the others');
  same([...up, ...stay].map((m) => m.score), [MOST, MOST, MOST, MOST, MOST, MOST, MOST, MOST, MOST - 1, MOST - 2], 'the scores the game reads');
  store(env, players[4], MOST, 5000);
  const note = ask(players[4], 'getCurrentLeagueGroupData').note;
  expect(note.endsWith(`place 1 of 10, XP ${5001 * MOST + 2} (the game shows ${MOST})`), `league note: ${note}`);
}

function sumsNeverOverflow({ makeLobby }) {
  for (const score of ['9007199254740991', '4611686018427387904', '9223372036854775807']) {
    const env = makeLobby();
    const [most, less] = [player(env), player(env)];
    finish(less, 1000);
    finish(most, 1);
    store(env, most, score, 3);
    let view;
    let country;
    try {
      view = league(most).current;
      country = ask(most, 'countryStatsReport').result.current_stats.stats[0];
    } catch (error) {
      expect(false, `sums of ${score} could not be read: ${error.message}`);
    }
    same(members(view).map((m) => [m.id, m.score]), [[most.id, MOST], [less.id, 1000]], `the league with sums of ${score}`);
    same(country.score_high_bits * 4294967296 + country.score_low_bits, Math.floor(Number.MAX_SAFE_INTEGER / 2), "the country's average XP");
    expect(country.total_aliens_killed_high_bits <= MOST, `kills the game reads as ${country.total_aliens_killed_high_bits | 0}`);
  }
}

// The calls of the report's log, in its order. The dump has the figures of mission 112. Mission 110 has the least XP that gives
// the hero levels gained during it, and the others are made up, above the limit of 0.3.0's Worker where it refused them.
const REPORT = [
  { mission: 108, xp: 38_000_000 }, // Alien Ship
  { mission: 109, xp: 96_000_000 }, // Ark Ship on LEGEND
  { mission: 110, xp: 118_951_216 }, // mission 1202 on LEGEND
  { mission: 111, xp: 210_000 }, // mission 1202 on LEGEND, left after seconds
  { mission: 112, xp: 11_253_582, kills: 305 }, // Alien Ship
];
const REPORT_ORDER = [108, 108, 108, 108, 109, 109, 109, 109, 110, 110, 110, 111, 110, 112, 112, 112, 112];

function reportedSession({ makeLobby }) {
  const env = makeLobby();
  const p = player(env);
  const missions = new Map(REPORT.map((m) => [m.mission, { ...m, run: runId(), settled: false, attempts: 0 }]));
  const seen = [];
  for (const id of REPORT_ORDER) {
    const m = missions.get(id);
    if (m.settled) continue; // the script resends only what was refused
    const answer = finish(p, m.xp, m.run, m.kills ?? 200);
    m.attempts += 1;
    m.settled = answer.status === 'ok';
    seen.push(`${id} ${answer.status}`);
    env.advance(5000);
  }
  const refused = seen.filter((s) => s.endsWith('bad_req')).length;
  expect(refused === 0, `${refused} of ${seen.length} submissions refused, ${[...missions.values()].filter((m) => !m.settled).length} missions lost`);
  same([...missions.values()].map((m) => m.attempts), [1, 1, 1, 1, 1], 'attempts of each mission');
  same(leagueXp(p), REPORT.reduce((sum, m) => sum + m.xp, 0), 'league XP of the session');
}

const PROPERTIES = {
  everyXpCounts: ['every XP a mission can have is counted', everyXpCounts],
  everyKillCountCounts: ['every number of kills a mission can have is counted', everyKillCountCounts],
  everyDifficultyCounts: ['a mission of every difficulty of every build is counted', everyDifficultyCounts],
  badFiguresNeverCount: ['figures the game cannot have are refused with their reason', badFiguresNeverCount],
  resendsCountOnce: ['a mission counts once however often it is sent', resendsCountOnce],
  firstFiguresStay: ['a mission sent again with other figures changes nothing', firstFiguresStay],
  identityOfOneAccount: ["a mission identity is its account's alone", identityOfOneAccount],
  characterOfTheConnection: ['a mission belongs to the character its own connection signed in with', characterOfTheConnection],
  neverTheLastCharacter: ['a connection without a login never plays for the last character of its account', neverTheLastCharacter],
  theOnlyCharacter: ['an account with one character needs no login for its XP to arrive', theOnlyCharacter],
  theSeatKeepsTheLogin: ['a connection that retakes its seat keeps the login of the lost one', theSeatKeepsTheLogin],
  theNamedCharacter: ['a mission belongs to the character the client names, of its own account only', theNamedCharacter],
  noResendForTheNextCharacter: ['a resend from before a change of the character is not given to the new one', noResendForTheNextCharacter],
  storedMissionsKeepTheirCharacter: ['a stored mission keeps its character whoever sends it again', storedMissionsKeepTheirCharacter],
  whatNoScriptSends: ['a mission no script sends is refused', whatNoScriptSends],
  roundOfTheFirstAnswer: ['a mission belongs to the round in which it was stored', roundOfTheFirstAnswer],
  nothingHalfStored: ['a write that fails leaves nothing behind', nothingHalfStored],
  whoTakesNoPart: ['who takes no part in a league is told why and changes none', whoTakesNoPart],
  sumsStayReadable: ['a league score never turns negative in the game', sumsStayReadable],
  placesFollowTheWholeSum: ['places and promotions follow the whole XP, also past what the game shows', placesFollowTheWholeSum],
  sumsNeverOverflow: ['no sum of XP or kills overflows', sumsNeverOverflow],
  reportedSession: ['the five missions of the report count at their first submission', reportedSession],
};

proveProperties(PROPERTIES);

test('the limit is the largest XP the scripts can add up', () => {
  assert.equal(MAX_MISSION_XP, MOST);
  assert.deepEqual(MISSION_LIMITS, { score: MOST, kills: MOST });
});

test('one to four players of a squad each count their own XP', () => {
  for (let size = 1; size <= 4; size++) {
    const env = current.makeLobby();
    const squad = Array.from({ length: size }, () => player(env));
    squad.forEach((p, i) => finish(p, 12_000_000 * (i + 1)));
    squad.forEach((p, i) => same(leagueXp(p), 12_000_000 * (i + 1), `player ${i + 1} of ${size}`));
  }
});

test('two computers of one account: other missions add up, the same mission counts once', () => {
  const env = current.makeLobby();
  const p = player(env);
  const c = env.connect('203.0.113.99');
  Object.assign(c, { account: p.c.account, secret: p.c.secret });
  c.hello({ name: 'Synthetic' });
  const second = player(env, { client: c, character: p.character });
  const run = runId();
  finish(p, 15_000_000, run);
  same(finish(second, 15_000_000, run).reason, 'duplicate_submission', 'the same mission');
  finish(second, 16_000_000);
  same(leagueXp(p), 31_000_000, 'league XP');
});

test('a character that becomes verified or modified changes what its stored missions count', () => {
  const env = current.makeLobby();
  const p = player(env, { integrity: -1 });
  finish(p, 33_000_000);
  same(league(p).current, undefined, 'league while unknown');
  player(env, { client: p.c, character: p.character, integrity: 0 });
  same(leagueXp(p), 33_000_000, 'league XP once verified');
  player(env, { client: p.c, character: p.character, integrity: 2 });
  same(leagueXp(p), 0, 'league XP once modified');
});

test('a flood is refused with its reason, stores nothing and leaves later missions alone', () => {
  const env = current.makeLobby();
  const p = player(env);
  let limited;
  for (let i = 0; i < 60 && !limited; i++) {
    const answer = finish(p, 1);
    if (answer.limited) limited = answer;
  }
  expect(limited, 'no limit was reached');
  same([limited.status, limited.reason], ['bad_req', 'rate_limited'], 'the refusal');
  expect(limited.retry_ms > 0 && limited.note.length > 0, 'the refusal has no note');
  const before = stored(env); // each of 1 XP
  env.advance(60_000);
  same(finish(p, 50).reason, 'counted', 'a mission later');
  same(leagueXp(p), before + 50, 'league XP');
});

test('missions survive a restart of the lobby on its database file, and so does what was already counted', (t) => {
  const file = join(fixture.path, 'lobby.sqlite');
  const clock = { now: 1_700_000_000_000 };
  const open = () => {
    const host = new LocalHost(sqliteStore(file), { now: () => clock.now, log: (text) => { throw new Error(text); } });
    const lobby = new Lobby(host, { local: true });
    let closed = false;
    const close = () => {
      if (!closed) host.sql.close();
      closed = true;
    };
    t.after(close);
    return { host, lobby, clock, close, connect: (ip) => new current.Client(lobby, host, ip) };
  };
  const first = open();
  const p = player(first);
  const run = runId();
  finish(p, MOST, run);
  finish(p, 70_000_000);
  const identity = { account: p.c.account, secret: p.c.secret };
  first.close();
  const second = open();
  const c = second.connect('198.51.100.9');
  Object.assign(c, identity);
  c.hello({ name: 'Synthetic' });
  const again = player(second, { client: c, character: p.character });
  same(finish(again, MOST, run).reason, 'duplicate_submission', 'the resend after the restart');
  same(stored(second), 2, 'stored missions');
  same(second.host.sql.get('SELECT SUM(score) AS s FROM unx_runs').s, MOST + 70_000_000, 'the stored sum');
  same(leagueXp(again), MOST, 'the league score the game reads');
  second.close();
});

test('two devices of one account at once: each mission stays with its character, whatever the order', () => {
  const env = current.makeLobby();
  const [a, b] = twoCharacters(env);
  const runs = Array.from({ length: 6 }, runId);
  for (const [i, run] of runs.entries()) {
    const own = i % 2 ? b : a;
    same(finish(own, 1000 * (i + 1), run).reason, 'counted', `mission ${i + 1}`);
    if (i === 2) player(env, { client: b.c, character: b.character });
    if (i === 3) player(env, { client: a.c, character: a.character });
    env.advance(3000);
  }
  for (const [i, run] of runs.entries()) same(finish(i % 2 ? a : b, 1000 * (i + 1), run).reason, 'duplicate_submission', `mission ${i + 1} from the other device`);
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b'), leagueXp(a)], [9000, 12000, 21000], 'XP of each character and of the league');
});

test('a login that is refused or incomplete changes neither the connection nor any XP', () => {
  const env = current.makeLobby();
  const [a, b] = twoCharacters(env);
  for (const character of [undefined, {}, { id: 7 }, { id: '' }, { id: 'x'.repeat(97) }]) same(ask(a, 'login', { data: { character }, client: { integrity: 0 } }).status, 'bad_req', show(character));
  same(ask(a, 'login', { data: { character: { id: 'character-b' } }, client: { integrity: 99 } }).status, 'bad_req', 'a login with impossible marks');
  same(finish(a, 500).reason, 'counted', 'the mission after them');
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b'), leagueXp(b)], [500, 0, 500], 'XP of each character');
  const stranger = env.connect('198.51.100.251');
  Object.assign(stranger, { account: a.c.account, secret: 'cd'.repeat(32) });
  same(stranger.hello({ name: 'Stranger' }).code, 'unauthorized', 'another secret');
  same(finish({ c: stranger }, 5).code, 'no_session', 'its mission');
  same(stored(env), 1, 'stored missions');
});

test('the lobby restarts between a mission and its answer: sockets that live on and seats keep their login, new ones need one', () => {
  const env = current.makeLobby();
  const [a, b] = twoCharacters(env);
  host(a);
  env.advance(60_000);
  const run = runId();
  finish(a, 20_000_000, run);
  a.c.lobby = b.c.lobby = env.lobby = new Lobby(env.host, {}); // the object woke up again, its sockets hibernated
  same(resend(a, 20_000_000, run, 1).reason, 'duplicate_submission', 'the resend');
  same([finish(a, 7).reason, finish(b, 9).reason], ['counted', 'counted'], 'both live connections');
  a.c.drop();
  b.c.drop();
  env.lobby = new Lobby(env.host, {}); // every socket is gone
  const back = secondComputer(env, a);
  same(back.c.call('room.resume', a.room).code, 'ok', 'the seat is still there');
  const pending = runId();
  same(resend(back, 11, pending, 1).reason, 'counted', 'a pending mission of 0.3.0, with the login kept in the seat');
  same(named(back, 11, { run: pending, character: 'character-a', retry: 2 }).reason, 'duplicate_submission', 'the same of the corrected client');
  same(finish(secondComputer(env, a), 13).reason, 'login_required', 'a new connection without the seat');
  same([xpOf(env, 'character-a'), xpOf(env, 'character-b')], [20_000_018, 9], 'XP of each character');
});

test('naming the character changes neither the identity of a mission nor the shape of its answer', () => {
  const env = current.makeLobby();
  const a = player(env, { character: 'character-a' });
  const run = runId();
  same(finish(a, 40, run).reason, 'counted', 'without a name');
  same(named(a, 40, { run }).reason, 'duplicate_submission', 'with one');
  same(Object.keys(named(a, 41)).filter((k) => !['re', 'code'].includes(k)).sort(), ['note', 'reason', 'result', 'status'], 'the answer');
});

test('an answer of before keeps its shape: status and result for the game, note and reason beside them', () => {
  const env = current.makeLobby();
  const p = player(env);
  same(Object.keys(finish(p, 1200)).filter((k) => !['re', 'code'].includes(k)).sort(), ['note', 'reason', 'result', 'status'], 'accepted');
  same(Object.keys(finish(p, -1)).filter((k) => !['re', 'code'].includes(k)).sort(), ['note', 'reason', 'status'], 'refused');
  same(Object.keys(env.lobby.unx.rankings.summary().counters).sort(), [...COUNTERS].sort(), 'the counters of the /admin page');
  expect(/^league round -?\d+, tier 0, place 1 of 1, XP 1200$/.test(ask(p, 'getCurrentLeagueGroupData').note), 'the league note');
});

// ---- the counter-proofs ----

const MUTANTS = [
  { id: 'limit-of-ten-million', property: 'everyXpCounts', symptom: '10000001 XP: bad_req',
    edits: [['score: MAX_MISSION_XP, kills', `get score() { ${REACHED}; return 10_000_000; }, kills`]] },
  { id: 'legend-missions-refused', property: 'everyDifficultyCounts', symptom: 'bad_req, not counted: score',
    edits: [['score: MAX_MISSION_XP, kills', `get score() { ${REACHED}; return 10_000_000; }, kills`]] },
  { id: 'reported-session-lost', property: 'reportedSession', symptom: '16 of 17 submissions refused, 4 missions lost',
    edits: [['score: MAX_MISSION_XP, kills', `get score() { ${REACHED}; return 10_000_000; }, kills`]] },
  { id: 'limit-of-100000-kills', property: 'everyKillCountCounts', symptom: '100001 kills: bad_req, not counted: aliens_killed',
    edits: [['kills: 0x7fffffff };', `get kills() { return ${REACHED} && 100_000; } };`]] },
  { id: 'no-upper-limit', property: 'badFiguresNeverCount', symptom: '2147483648,"aliens_killed":1} with run',
    edits: [['return value < 0 || value > most ?', `return value < 0 || (${REACHED} && false) ?`]] },
  { id: 'negative-xp-counted', property: 'badFiguresNeverCount', symptom: '"score":-1,"aliens_killed":1} with run',
    edits: [['return value < 0 || value > most ?', `return (${REACHED} && false) || value > most ?`]] },
  { id: 'fractions-counted', property: 'badFiguresNeverCount', symptom: '"score":1.5,"aliens_killed":1} with run',
    edits: [['if (!Number.isInteger(value))', `if (!Number.isInteger(value) && !${REACHED})`]] },
  { id: 'missing-score-is-zero', property: 'badFiguresNeverCount', symptom: '{"aliens_killed":1} with run',
    edits: [['if (data.score === undefined) return', `if (data.score === undefined) { ${REACHED}; data.score = 0; }\n  if (data.score === undefined) return`]] },
  { id: 'one-reason-for-everything', property: 'badFiguresNeverCount', symptom: 'reason for undefined',
    edits: [['return { ...refuse(), ...why };', `return ${REACHED} && { ...refuse(), reason: 'malformed', note: why.note };`]] },
  { id: 'note-repeats-the-text', property: 'badFiguresNeverCount', symptom: 'note: not counted: score is PrivateText',
    edits: [["${name} is a ${value === null ? 'null' : typeof value}, not a number", `\${name} is \${${REACHED} && value}, not a number`]] },
  { id: 'resend-is-another-mission', property: 'resendsCountOnce', symptom: 'a resend: ok, counted',
    edits: [["'SELECT score, kills, character FROM unx_runs WHERE account = ? AND run = ?', att.account, msg.run)", `'SELECT score, kills, character FROM unx_runs WHERE account = ? AND run = ? AND at = ?', att.account, msg.run, this.now())`],
      ['att.account, msg.run, profile.character', `att.account, ${REACHED} && msg.run + now, profile.character`]] },
  { id: 'resend-moves-to-the-new-round', property: 'roundOfTheFirstAnswer', symptom: 'the league of the new round',
    edits: [['      if (stored) return;\n', `      if (stored && ${REACHED}) {\n        this.sql.run('UPDATE unx_runs SET round = ? WHERE run = ?', this.roundOf(now), msg.run);\n        this.enroll(att.account, now);\n        return;\n      }\n`]] },
  { id: 'resend-raises-the-score', property: 'firstFiguresStay', symptom: `league XP after other figures: ${MOST}, not 10000000`,
    edits: [['      if (stored) return;\n', `      if (stored) {\n        ${REACHED};\n        this.sql.run('UPDATE unx_runs SET score = MAX(score, ?) WHERE account = ? AND run = ?', d.score, att.account, msg.run);\n        return;\n      }\n`]] },
  { id: 'other-figures-called-a-resend', property: 'firstFiguresStay', symptom: 'for a stored mission: duplicate_submission, already counted',
    edits: [['if (differs) {', `if (differs && !${REACHED}) {`]] },
  { id: 'identity-shared-by-accounts', property: 'identityOfOneAccount', symptom: 'with the same identity: "duplicate_mismatch"',
    edits: [["'SELECT score, kills, character FROM unx_runs WHERE account = ? AND run = ?', att.account, msg.run)", `'SELECT score, kills, character FROM unx_runs WHERE run = ?', ${REACHED} && msg.run)`],
      ["earlier ? { character: earlier.character } : msg", 'msg']] },
  { id: 'account-decides-the-character', property: 'characterOfTheConnection', symptom: 'while the modified one signed in last: ',
    edits: [['const own = player ? this.character(att, msg) : null;', `const own = player && ${REACHED} ? (({ character, integrity }) => ({ character, integrity }))(this.profile(att.account)) : null;`]] },
  { id: 'modified-computer-counts', property: 'characterOfTheConnection', symptom: 'after the verified one signed in: ok, counted',
    edits: [['return own ? { ...player, ...own } : null;', `return own ? { ...player, ...own, integrity: ${REACHED} && this.profile(att.account).integrity & own.integrity } : null;`]] },
  { id: 'last-character-without-login', property: 'neverTheLastCharacter', symptom: 'a connection without a login: ok, counted',
    edits: [['return known.length === 1 ? known[0] : null;', `return ${REACHED} && this.sql.get(\`\${columns} AND character = (SELECT character FROM unx_players WHERE account = ?)\`, att.account, att.account);`]] },
  { id: 'login-never-asked-for', property: 'neverTheLastCharacter', symptom: 'makes the game sign in again: "ok"', file: 'lobby.js',
    edits: [["if (answer === SIGN_IN_AGAIN) fail('link_lost');", `if (answer === SIGN_IN_AGAIN && !${REACHED}) fail('link_lost');`]] },
  { id: 'only-character-refused', property: 'theOnlyCharacter', symptom: 'the only character of the account: bad_req, login_required',
    edits: [['return known.length === 1 ? known[0] : null;', `return known.length === 1 && !${REACHED} ? known[0] : null;`]] },
  { id: 'seat-without-its-login', property: 'theSeatKeepsTheLogin', symptom: 'the successor of a closed connection: bad_req, login_required', file: 'lobby.js',
    edits: [['this.holdSeat(member, att.hero,', `this.holdSeat(member, ${REACHED} ? undefined : att.hero,`]] },
  { id: 'open-seat-without-its-login', property: 'theSeatKeepsTheLogin', symptom: 'the successor of a connection that still looks open: bad_req, login_required', file: 'lobby.js',
    edits: [['=== (member.conn ?? member.grace_until)', `=== (${REACHED} && member.grace_until)`]] },
  { id: 'seat-login-of-another-worker', property: 'theSeatKeepsTheLogin', symptom: 'the login of a seat another Worker had: "counted"', file: 'lobby.js',
    edits: [['return login && login.held ===', `return login && ${REACHED} || login?.held ===`]] },
  { id: 'name-ignored', property: 'theNamedCharacter', symptom: 'a named character without a login: bad_req, login_required',
    edits: [["    if (msg.character !== undefined) {\n      return typeof", `    if (msg.character !== undefined && !${REACHED}) {\n      return typeof`],
      ["if (msg.character !== undefined) return fault('unknown", "if (msg.character === null) return fault('unknown"]] },
  { id: 'name-of-any-account', property: 'theNamedCharacter', symptom: 'named "character-of-another-account": ok, counted',
    edits: [['this.sql.get(`${columns} AND character = ?`, att.account, msg.character) ?? null : null;', `this.sql.get('SELECT character, integrity, rowid AS row FROM unx_characters WHERE character = ?', ${REACHED} && msg.character) ?? null : null;`]] },
  { id: 'resend-follows-the-login', property: 'noResendForTheNextCharacter', symptom: 'five seconds after the change: ok, counted',
    edits: [['return attempts > 0 && this.now()', `return !${REACHED} && attempts > 0 && this.now()`]] },
  { id: 'every-login-is-a-change', property: 'noResendForTheNextCharacter', symptom: 'a resend after a routine login: "login_required"', file: 'unx.js',
    edits: [['if (att.hero?.row !== hero) att.hero', `if (${REACHED}) att.hero`]] },
  { id: 'stored-mission-changes-hands', property: 'storedMissionsKeepTheirCharacter', symptom: 'a stored mission from another name: ok, character_modified',
    edits: [["earlier ? { character: earlier.character } : msg", `earlier && !${REACHED} ? { character: earlier.character } : msg`]] },
  { id: 'empty-mission-joins-a-league', property: 'whatNoScriptSends', symptom: '{}: ok, counted_without_xp',
    edits: [['if (!earlier && d.score === 0 &&', `if (!earlier && !${REACHED} && d.score === 0 &&`]] },
  { id: 'any-number-of-attempts', property: 'whatNoScriptSends', symptom: '"retry_count":4}: ok, counted',
    edits: [["data.retry_count ?? 0, MISSION_RESENDS, 'invalid_retry'", `data.retry_count ?? 0, ${REACHED} && 99, 'invalid_retry'`]] },
  { id: 'half-stored-mission', property: 'nothingHalfStored', symptom: 'stored missions after the failed write: 1',
    edits: [["    this.sql.transaction(() => {\n      stored =", `    ((work) => ${REACHED} && work())(() => {\n      stored =`]] },
  { id: 'modified-character-counts', property: 'whoTakesNoPart', symptom: '{"integrity":1}: ok, counted',
    edits: [["    if (state === 'modified') {\n      this.count('stats_excluded');", `    if (state === 'modified' && !${REACHED}) {\n      this.count('stats_excluded');`],
      ["const now = this.now();\n    const shown = state === 'verified' ||", "const now = this.now();\n    const shown = state !== 'unknown' ||"]] },
  { id: 'private-statistics-stored', property: 'whoTakesNoPart', symptom: '{"statistics":false}: ok, counted',
    edits: [["    if (profile.statistics === 0) {\n      this.count('stats_private');", `    if (profile.statistics === 0 && !${REACHED}) {\n      this.count('stats_private');`]] },
  { id: 'unverified-character-counts', property: 'whoTakesNoPart', symptom: '{"integrity":-1}: ok, counted',
    edits: [["const now = this.now();\n    const shown = state === 'verified' ||", `const now = this.now();\n    const shown = ${REACHED} ||`]] },
  { id: 'score-of-32-unsigned-bits', property: 'sumsStayReadable', symptom: 'a league score the game prints as -',
    edits: [['score: Math.min(r.score, MAX_MISSION_XP) });', `score: ${REACHED} && Math.min(r.score, 0xffffffff) });`]] },
  { id: 'zones-use-the-shown-score', property: 'placesFollowTheWholeSum', symptom: 'promoted: []',
    edits: [['const zones = zonesOf(rows, tier', `const zones = zonesOf(rows.map((r) => ({ ...r, score: ${REACHED} && Math.min(r.score, MAX_MISSION_XP) })), tier`]] },
  { id: 'note-tells-the-shown-score', property: 'placesFollowTheWholeSum', symptom: `place 1 of 10, XP ${MOST}`,
    edits: [['const xp = rows[place]?.score ?? 0;', `const xp = ${REACHED} && Math.min(rows[place]?.score ?? 0, MAX_MISSION_XP);`]] },
  { id: 'sum-of-any-size', property: 'sumsNeverOverflow', symptom: 'sums of 9007199254740991 could not be read', file: 'country_totals.js',
    edits: [['`CAST(MIN(TOTAL(${column}), ${MOST}) AS INTEGER)`', `(${REACHED}, \`SUM(\${column})\`)`]] },
];

proveMutants(fixture, PROPERTIES, MUTANTS);
