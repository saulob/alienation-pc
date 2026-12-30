// The leagues do not ask which build of the game a player has: one group for the three, the same places, promotions and
// demotions as if all had one build, and the client of a build that reached its leagues later finds its earlier rounds.
//   node --no-warnings --test-reporter=spec test/league_build_parity.test.js
import { openFixture, proveMutants, proveProperties, REACHED, same } from './support/counter_proofs.js';
import { ask, finish, league, members, player, secondComputer } from './support/synthetic.js';

const WEEK = 7 * 24 * 3600 * 1000;
const BUILDS = ['CUSA00062-1.00', 'CUSA04430-1.00', 'CUSA00062-1.06'];
const fixture = openFixture('alienation-league-builds');
const whole = (row) => ('score_high_bits' in row ? row.score_high_bits * 2 ** 32 + row.score_low_bits : row.score);

// The game started anew, perhaps after an update.
function again(env, p, build, ip) {
  p.c.drop();
  const c = Object.assign(env.connect(ip), { account: p.c.account, secret: p.c.secret });
  c.hello({ name: 'Synthetic', build });
  return player(env, { client: c, character: p.character, build });
}

// Twenty players over three rounds, the best of one round the last of the next; `buildOf` says which build each one plays.
function season(makeLobby, buildOf) {
  const env = makeLobby();
  const first = Array.from({ length: 20 }, (_, i) => player(env, { build: buildOf(i) }));
  const place = new Map(first.map((p, i) => [p.id, i]));
  const names = (rows) => rows.map((row) => [place.get(row.id), whole(row)]);
  const zones = (view) => ['members_promote', 'members_remain', 'members_demote'].map((zone) => names(view[zone]));
  const seen = [];
  let players = first;
  for (let round = 0; round < 3; round += 1) {
    players.forEach((p, i) => { for (let n = 0; n < 3; n += 1) finish(p, 1_500_000_000 + i * (round === 1 ? -1000 : 1000)); });
    seen.push(players.map((p) => {
      const { current, concluded } = league(p);
      return { tier: current.tier_index, current: zones(current), before: (concluded ?? []).map(zones), ends: current.end_time };
    }));
    env.advance(WEEK);
    players = players.map((p, i) => again(env, p, buildOf(i), `192.0.2.${round * 20 + i + 1}`));
  }
  return { seen, groups: env.host.sql.get('SELECT COUNT(*) AS n FROM unx_league_groups').n };
}

function oneLeagueForAll({ makeLobby }) {
  const env = makeLobby();
  const three = BUILDS.map((build) => player(env, { build }));
  three.forEach((p, i) => finish(p, 1000 * (i + 1)));
  const views = three.map((p) => league(p).current);
  same(members(views[0]).map((m) => m.id), three.map((p) => p.id).reverse(), 'the places of the three builds');
  for (const [i, view] of views.entries()) same(view, views[0], `the league ${BUILDS[i]} sees`);
}

function theBuildDecidesNothing({ makeLobby }) {
  const mixed = season(makeLobby, (i) => BUILDS[i % 3]);
  for (const build of BUILDS) same(mixed, season(makeLobby, () => build), `three rounds of mixed builds beside those of ${build}`);
  const tiers = mixed.seen.map((round) => round.map((p) => p.tier).join(''));
  same(tiers, ['00000000000000000000', '00000001110000000111', '11100002110001000110'], 'the tiers of three rounds');
}

function anotherBuildOfTheSamePlayer({ makeLobby }) {
  const env = makeLobby();
  const old = player(env, { build: BUILDS[0] });
  for (let n = 0; n < 3; n += 1) finish(old, 2_000_000_000);
  const update = again(env, old, BUILDS[2], '192.0.2.1');
  finish(update, 5);
  const row = members(league(update).current);
  same(row.map((m) => [m.id, whole(m)]), [[old.id, 6_000_000_005]], 'the player after the update');
  same(ask(update, 'getCurrentLeagueGroupData').status, 'ok', 'the league over the other build');
}

function cheatsCountInNoBuild({ makeLobby }) {
  const env = makeLobby();
  const all = BUILDS.map((build) => player(env, { build }));
  all.forEach((p, i) => finish(p, 100 + i));
  for (const [i, p] of all.entries()) {
    for (const integrity of [1, 4]) finish(secondComputer(env, p, { character: `marked ${i} ${integrity}`, integrity, build: BUILDS[i] }), 1_000_000);
  }
  same(members(league(all[0]).current).map((m) => m.score), [102, 101, 100], 'the XP of players with a marked character beside');
}

const PROPERTIES = {
  oneLeagueForAll: ['players of the three builds share one league and see the same', oneLeagueForAll],
  theBuildDecidesNothing: ['rounds, promotions and demotions are the same for any mix of builds', theBuildDecidesNothing],
  anotherBuildOfTheSamePlayer: ['a player keeps the league over an update of the game', anotherBuildOfTheSamePlayer],
  cheatsCountInNoBuild: ['a modified or unverified character adds nothing in any build', cheatsCountInNoBuild],
};
proveProperties(PROPERTIES);

const COUNTED = 'AND ${this.counted()} GROUP BY c.account, hidden';
const MUTANTS = [
  { id: 'a-league-for-each-player', property: 'oneLeagueForAll', symptom: 'the places of the three builds',
    edits: [['const tier = this.nextTier(account, round);', `const tier = this.nextTier(account, round) + (${REACHED} ? account % 3 : 0);`]] },
  { id: 'a-new-player-first', property: 'oneLeagueForAll', symptom: 'the places of the three builds',
    edits: [['members.sort((a, b) => b.score - a.score)', `members.sort((a, b) => ${REACHED} && b.joined - a.joined)`]] },
  { id: 'nobody-is-promoted', property: 'theBuildDecidesNothing', symptom: 'the tiers of three rounds',
    edits: [['if (zones.promote.some((r) => r.account === account)) return', `if (zones.promote.some((r) => !${REACHED} && r.account === account)) return`]] },
  { id: 'nobody-is-demoted', property: 'theBuildDecidesNothing', symptom: 'the tiers of three rounds',
    edits: [['if (zones.demote.some((r) => r.account === account)) return', `if (zones.demote.some((r) => !${REACHED} && r.account === account)) return`]] },
  { id: 'every-character-counts', property: 'cheatsCountInNoBuild', symptom: 'the XP of players with a marked character beside',
    edits: [[COUNTED, COUNTED.replace('this.counted()', `${REACHED} ? '1' : ''`)]] },
  { id: 'a-login-starts-anew', property: 'anotherBuildOfTheSamePlayer', symptom: 'the player after the update',
    edits: [['round = ? AND account = ? AND rowid > ? AND rowid <= ?', `round = ? AND account = ? AND rowid > ? + \${${REACHED} ? 3 : 0} AND rowid <= ?`]] },
];
proveMutants(fixture, PROPERTIES, MUTANTS);
