// The hero levels above the 30th, up to 299 (300 on the screen): the Worker keeps the level a game sends, whichever build
// sends it, and no level changes the league or what the player's record says of cheats.
//   node --no-warnings --test-reporter=spec test/level_cap.test.js
import { expect, openFixture, proveMutants, proveProperties, REACHED, same } from './support/counter_proofs.js';
import { ask, finish, league, members, player } from './support/synthetic.js';

const BUILDS = ['CUSA00062-1.00', 'CUSA04430-1.00', 'CUSA00062-1.06'];
const LEVELS = [0, 1, 28, 29, 30, 248, 249, 250, 254, 255, 256, 257, 298, 299, 300, 301];
const fixture = openFixture('alienation-level-cap');

const character = (id, above) => ({ id, armor: 'health_regen', level: 29, paragon_level: above, game_mode: 'normal' });
const signIn = (p, above, build) => ask(p, 'login', { data: { character: character(p.character, above) },
  client: { country: 'br', statistics: true, integrity: 0 }, build });
function seenBy(p, other) {
  const answer = ask(p, 'getOtherPlayerData', { data: { ids: [other.id] } });
  expect(answer.status === 'ok' && answer.result.length === 1, 'the other player is not found');
  return answer.result[0].character;
}

function loginKeepsTheLevel({ makeLobby }) {
  const env = makeLobby();
  const friend = player(env);
  for (const build of BUILDS) {
    const p = player(env, { build });
    for (const above of LEVELS) {
      env.advance(5000);
      same(signIn(p, above, build).status, 'ok', `a login at level ${above}`);
      same(seenBy(friend, p), { armor: 'health_regen', level: 29, paragon_level: above }, `the level of a login of ${build}`);
    }
  }
}

function riseKeepsTheLevel({ makeLobby }) {
  const env = makeLobby();
  const friend = player(env);
  const p = player(env, { build: BUILDS[0] });
  for (const above of LEVELS) {
    env.advance(5000);
    same(ask(p, 'updateOwnPlayerData', { data: { character: character(p.character, above) } }).status, 'ok', `a rise to level ${above}`);
    same(seenBy(friend, p).paragon_level, above, 'the level after a rise');
  }
}

function levelsDoNotCountInTheLeague({ makeLobby }) {
  const env = makeLobby();
  const levels = LEVELS.filter((above) => ![1, 28, 248, 254, 257, 301].includes(above)); // one group of ten
  const all = levels.map((above, i) => {
    const p = player(env, { build: BUILDS[i % 3] });
    signIn(p, above, BUILDS[i % 3]);
    return p;
  });
  all.forEach((p, i) => finish(p, 1000 + i));
  const rows = members(league(all[0]).current);
  same(rows.map((row) => row.score), levels.map((_, i) => 1000 + levels.length - 1 - i), 'the league of players of every level');
  const flags = env.host.sql.all('SELECT DISTINCT integrity FROM unx_characters').map((row) => row.integrity);
  same(flags, [0], 'the integrity of characters of every level');
}

const PROPERTIES = {
  loginKeepsTheLevel: ['a login keeps every level, in the three builds', loginKeepsTheLevel],
  riseKeepsTheLevel: ['a rise keeps every level', riseKeepsTheLevel],
  levelsDoNotCountInTheLeague: ['no level counts in the league or as a cheat', levelsDoNotCountInTheLeague],
};
proveProperties(PROPERTIES);

const LOGIN = 'const paragon = count(c.paragon_level, UNX_LIMITS.maxLevel);';
const RISE = 'c.level, c.paragon_level ?? 0, this.now(), att.account, player.character,';
const MUTANTS = [
  { id: 'login-level-in-one-byte', property: 'loginKeepsTheLevel', symptom: '"paragon_level":0}, not {"armor":"health_regen","level":29,"paragon_level":256}', file: 'unx.js',
    edits: [[LOGIN, `const paragon = count(c.paragon_level, UNX_LIMITS.maxLevel) & (${REACHED} ? 255 : 0);`]] },
  { id: 'login-level-of-the-old-limit', property: 'loginKeepsTheLevel', symptom: '"paragon_level":249}, not {"armor":"health_regen","level":29,"paragon_level":250}', file: 'unx.js',
    edits: [[LOGIN, `const paragon = count(c.paragon_level, ${REACHED} ? 249 : 0);`]] },
  { id: 'rise-level-in-one-byte', property: 'riseKeepsTheLevel', symptom: 'the level after a rise: 0, not 256', file: 'unx.js',
    edits: [[RISE, `c.level, (c.paragon_level ?? 0) & (${REACHED} ? 255 : 0), this.now(), att.account, player.character,`]] },
  { id: 'rise-lost', property: 'riseKeepsTheLevel', symptom: 'the level after a rise: 95, not 0', file: 'unx.js',
    edits: [["if (!player) return this.rankings.nobody(att, msg).reason === 'login_required' ? SIGN_IN_AGAIN : refuse();", `if (!player || ${REACHED}) return ok();`]] },
];
proveMutants(fixture, PROPERTIES, MUTANTS);
