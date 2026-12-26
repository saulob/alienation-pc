// Synthetic players, computers and missions for the tests of the league XP.
import { ROOM } from '../harness.js';
import { expect, same, show } from './counter_proofs.js';

let nextRun = 0;
export const runId = () => (++nextRun).toString(16).padStart(32, '0');

let signedIn = 0;
export function player(env, { integrity = 0, statistics = true, country = 'br', build = 'CUSA00062-1.06', client, character } = {}) {
  signedIn += 1;
  const c = client ?? env.connect(`198.51.${Math.floor(signedIn / 200)}.${(signedIn % 200) + 1}`);
  if (!client) c.hello({ name: `Synthetic${signedIn}`, build });
  const id = character ?? `${signedIn}-synthetic-character`;
  const login = c.call('unx.request', { req: 'login', data: { character: { id, armor: 'health_regen', level: 30, paragon_level: 95,
    game_mode: 'normal' } }, client: { country, statistics, integrity }, build });
  expect(login.status === 'ok', `login refused: ${show(login)}`);
  return { c, id: login.result.id, character: id, env };
}
export const ask = (p, req, body = {}) => p.c.call('unx.request', { req, ...body });
// The request of every client since the rankings exist, 0.3.0 included.
export const submit = (p, data, run) => ask(p, 'submitMissionEndStats', { data, run, client: { country: 'br', statistics: true }, build: 'CUSA00062-1.06' });
export const finish = (p, score, run = runId(), kills = 40) => submit(p, { score, aliens_killed: kills, league_group_id: 1 }, run);
export const league = (p) => ask(p, 'getCurrentLeagueGroupData').result;
export const members = (view) => (view ? [...view.members_promote, ...view.members_remain, ...view.members_demote] : []);
export const leagueXp = (p) => members(league(p).current).find((m) => m.id === p.id)?.score;
export const stored = (env) => env.host.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n;

// Another computer of the same account, signed in with `options`.
export function secondComputer(env, p, options) {
  const c = env.connect('203.0.113.99');
  Object.assign(c, { account: p.c.account, secret: p.c.secret });
  c.hello({ name: `Synthetic${c.account}` });
  return options ? player(env, { client: c, ...options }) : { ...p, c };
}

// The corrected client names the mission's character, the one of 0.3.0 does not.
export const named = (p, score, { run = runId(), character = p.character, retry } = {}) => ask(p, 'submitMissionEndStats',
  { data: { score, aliens_killed: 40, league_group_id: 1, ...(retry !== undefined && { retry_count: retry }) }, run, character });
export const resend = (p, score, run, retry) => submit(p, { score, aliens_killed: 40, league_group_id: 1, retry_count: retry }, run);
export const xpOf = (env, character) => env.host.sql.get('SELECT TOTAL(score) AS xp FROM unx_runs WHERE character = ?', character).xp;
export const levelOf = (env, character) => env.host.sql.get('SELECT level FROM unx_characters WHERE character = ?', character).level;
export const levelUp = (p, level, body = {}) => ask(p, 'updateOwnPlayerData', { data: { character: { level, paragon_level: 1 } }, ...body });

// The same game after its lobby socket was replaced; the game's own UNX connection noticed nothing.
export function reconnected(env, p, { closed = true } = {}) {
  if (closed) p.c.drop();
  const back = secondComputer(env, p);
  if (p.room) same(back.c.call('room.resume', p.room).code, 'ok', 'the seat retaken');
  return back;
}
export function host(p) {
  const created = p.c.call('room.create', ROOM);
  same(created.code, 'ok', 'the room');
  p.room = { room: created.room.id, member: created.me };
  return p;
}
export const twoCharacters = (env) => {
  const a = player(env, { character: 'character-a' });
  return [a, secondComputer(env, a, { character: 'character-b' })];
};

// The same numbers for the same seed.
export function randomOf(seed) {
  let s = seed;
  return (n) => {
    s = (s + 0x6d2b79f5) >>> 0;
    let t = Math.imul(s ^ (s >>> 15), 1 | s);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) % n;
  };
}

// The figures from every stored mission, as the Workers up to 0.3.0 read them for each report.
export function everyMission(sql) {
  return sql.all(`SELECT r.country, SUM(r.score) AS score, SUM(r.kills) AS kills, COUNT(DISTINCT r.account) AS players FROM unx_runs r
    JOIN unx_players p ON p.account = r.account JOIN unx_characters c ON c.account = r.account AND c.character = r.character
    WHERE r.country != '' AND p.statistics = 1 AND c.integrity = 0 GROUP BY r.country ORDER BY r.country`)
    .map((r) => ({ country: r.country, score_high_bits: Math.floor(Math.floor(r.score / r.players) / 2 ** 32), score_low_bits: Math.floor(r.score / r.players) % 2 ** 32,
      score_ratio: r.score / r.players, total_aliens_killed_high_bits: Math.floor(r.kills / 2 ** 32), total_aliens_killed_low_bits: r.kills % 2 ** 32 }));
}
