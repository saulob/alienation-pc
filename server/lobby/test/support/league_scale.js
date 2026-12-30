// Leagues, countries and a score board of many made-up missions, and the same figures worked out without the Worker's SQL.
import { expect, same } from './counter_proofs.js';
import { randomOf } from './synthetic.js';

export const NOW = Date.parse('2026-12-30T12:00:00Z');
export const BOARD = 3;
const COUNTRIES = ['br', 'de', 'jp', 'us', ''];
const GROUP = 10;
const MARK = 1;
const UNKNOWN = 4;

// accounts, characters of each; `skewed`: few accounts play most missions.
export const DISTRIBUTIONS = {
  '1 account, 1 character': () => ({ accounts: 1, characters: 1 }),
  '1 account, 4 characters': () => ({ accounts: 1, characters: 4 }),
  '10 accounts, 1 character': () => ({ accounts: 10, characters: 1 }),
  '10 accounts, 4 characters': () => ({ accounts: 10, characters: 4 }),
  '100 accounts, 4 characters': () => ({ accounts: 100, characters: 4 }),
  'many players': (missions) => ({ accounts: Math.max(20, missions / 50), characters: 3, skewed: true }),
};
export const STATES = ['verified', 'unknown', 'modified', 'recovered', 'mixed'];

export function fill(env, missions, { accounts, characters, skewed }, rounds) {
  const { sql } = env.host;
  const last = env.lobby.unx.rankings.roundOf(NOW);
  const player = skewed ? `CAST(${accounts} * pow((i * 2654435761 % 4294967296) / 4294967296.0, 3) AS INTEGER)` : `i % ${accounts}`;
  const upTo = (n) => `WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i + 1 < ${n})`;
  sql.transaction(() => {
    sql.run(`${upTo(accounts)} INSERT INTO accounts (account, secret_hash, name, code, created, seen)
      SELECT 1000000 + i, 'x', 'P' || i, printf('%08d', i), 0, 0 FROM n`);
    for (let a = 0; a < accounts; a++) {
      sql.run('INSERT INTO unx_players (account, country, character, first_login, last_login, statistics) VALUES (?, ?, ?, 0, 0, ?)',
        String(1000000 + a), COUNTRIES[a % COUNTRIES.length], 'hero-0', a % 20 === 19 ? 0 : 1);
    }
    sql.run(`${upTo(accounts * characters)} INSERT INTO unx_characters
      SELECT 1000000 + i / ${characters}, 'hero-' || (i % ${characters}), 'x', 'normal', 30, 1, 0, 0, 0 FROM n`);
    sql.run(`${upTo(accounts)} INSERT INTO unx_scores SELECT ${BOARD}, 1000000 + i, i % 7, '', 'hero-' || (i % ${characters}), i % 5 FROM n`);
    for (let r = 0; r < rounds; r++) {
      sql.run(`${upTo(accounts)} INSERT INTO unx_league_members (round, account, group_id, tier, score, missions, joined)
        SELECT ${last - r}, 1000000 + i, ${r * accounts} + i / ${GROUP} + 1, 0, 0, 0, i % 3 FROM n`);
    }
    sql.run(`${upTo(missions)} INSERT INTO unx_runs (account, run, character, country, score, kills, round, at)
      SELECT p.account, printf('%032x', i), 'hero-' || (i / ${accounts} % ${characters}), p.country, 1000 + i % 77, i % 9,
        ${last} - i / ${accounts * characters} % ${rounds}, ${NOW} FROM n JOIN unx_players p ON p.account = CAST(1000000 + ${player} AS TEXT)`);
  });
  same(sql.get('SELECT COUNT(*) AS n FROM unx_runs').n, missions, 'missions stored');
  return sql.all('SELECT rowid AS id, account, character, country, score, kills, round FROM unx_runs');
}

// Every recovered character was recovered at a time of its own.
export function setState(env, state, missions) {
  const { sql } = env.host;
  const random = randomOf(missions);
  sql.transaction(() => {
    sql.run('DELETE FROM unx_recoveries');
    sql.run("DELETE FROM meta WHERE k = 'country_runs'");
    sql.all('SELECT account, character FROM unx_characters ORDER BY account, character').forEach(({ account, character }, i) => {
      const kind = state === 'mixed' ? ['recovered', 'verified', 'recovered', 'unknown', 'recovered', 'modified', 'recovered then marked'][i % 7] : state;
      const recovered = kind.startsWith('recovered');
      sql.run('UPDATE unx_characters SET integrity = ? WHERE account = ? AND character = ?', kind === 'verified' ? 0 : kind === 'unknown' ? UNKNOWN : MARK, account, character);
      if (recovered) {
        sql.run('INSERT INTO unx_recoveries (account, character, granted, integrity, runs_after, scores_from) VALUES (?, ?, 1, ?, ?, ?)',
          account, character, kind === 'recovered' ? 0 : MARK, random(missions), random(5));
      }
    });
  });
  env.lobby = new env.lobby.constructor(env.host, {});
}

// What counts, from the rows alone.
export function reference(sql, runs) {
  const key = (r) => `${r.account}/${r.character}`;
  const recoveries = new Map(sql.all('SELECT * FROM unx_recoveries').map((r) => [key(r), r]));
  const players = new Map(sql.all('SELECT * FROM unx_players').map((p) => [p.account, p]));
  const heroes = new Map(sql.all('SELECT * FROM unx_characters').map((c) => {
    const decided = recoveries.get(key(c));
    const clean = (decided ? decided.integrity : c.integrity) === 0;
    return [key(c), { counts: clean && players.get(c.account).statistics === 1, after: decided?.runs_after ?? 0, from: decided?.scores_from ?? 0 }];
  }));
  const xp = new Map();
  const countries = new Map();
  for (const r of runs) {
    const hero = heroes.get(key(r));
    if (!hero.counts || r.id <= hero.after) continue;
    const place = `${r.round}/${r.account}`;
    xp.set(place, (xp.get(place) ?? 0) + r.score);
    if (!r.country) continue;
    if (!countries.has(r.country)) countries.set(r.country, { country: r.country, score: 0, kills: 0, players: new Set() });
    const c = countries.get(r.country);
    c.score += r.score;
    c.kills += r.kills;
    c.players.add(r.account);
  }
  const groups = new Map();
  for (const m of sql.all('SELECT round, group_id, account, joined FROM unx_league_members')) {
    const id = `${m.round}/${m.group_id}`;
    if (!groups.has(id)) groups.set(id, []);
    groups.get(id).push({ ...m, score: xp.get(`${m.round}/${m.account}`) ?? 0 });
  }
  const text = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
  for (const members of groups.values()) members.sort((a, b) => b.score - a.score || a.joined - b.joined || text(a.account, b.account));
  const scores = sql.all('SELECT * FROM unx_scores').filter((s) => heroes.get(key(s)).counts && s.recorded >= heroes.get(key(s)).from)
    .sort((a, b) => b.score - a.score || a.recorded - b.recorded || text(a.account, b.account));
  return { groups, scores, countries: [...countries.values()].map((c) => ({ ...c, players: c.players.size })).sort((a, b) => text(a.country, b.country)) };
}

export function checkFigures(env, runs, what) {
  const { sql } = env.host;
  const { rankings } = env.lobby.unx;
  const wanted = reference(sql, runs);
  const spent = { league: 0, countries: 0, board: 0 };
  const timed = (name, work) => {
    const began = performance.now();
    const result = work();
    spent[name] += performance.now() - began;
    return result;
  };
  for (const [id, members] of wanted.groups) {
    const [round, group] = id.split('/').map(Number);
    const got = timed('league', () => rankings.standings(group, round));
    same(got.map((m) => [m.account, m.score]), members.map((m) => [m.account, m.score]), `${what}: league ${id}`);
  }
  const rows = timed('countries', () => rankings.countries.rows());
  same(rows.map((r) => [r.country, r.score, r.kills, r.players]), wanted.countries.map((r) => [r.country, r.score, r.kills, r.players]), `${what}: countries`);
  const page = timed('board', () => rankings.scoreRange({ account: '1000000' }, { board: BOARD, start: 0, count: 100 })).result;
  const place = (s) => 1 + wanted.scores.filter((other) => other.score > s.score).length;
  same([page.total, page.entries.map((e) => [e.name, e.score, e.rank])],
    [wanted.scores.length, wanted.scores.slice(0, 100).map((s) => [`P${Number(s.account) - 1000000}`, s.score, place(s)])], `${what}: score board`);
  return { ...spent, leagues: wanted.groups.size };
}

// Every league of the database reads each mission of its members once at most, found by the index of the rounds.
export function checkReads(env, what) {
  const { sql } = env.host;
  const { all, get } = sql;
  for (const { round, group_id } of all('SELECT DISTINCT round, group_id FROM unx_league_members')) {
    const asked = [];
    sql.get = (query, ...args) => { asked.push([query, args]); return get(query, ...args); };
    sql.all = (query, ...args) => { if (/unx_runs/.test(query)) asked.push([query, args]); return all(query, ...args); };
    try { env.lobby.unx.rankings.standings(group_id, round); } finally { Object.assign(sql, { all, get }); }
    let read = 0;
    for (const [query, args] of asked) {
      const plan = all(`EXPLAIN QUERY PLAN ${query}`, ...args).map((step) => step.detail).filter((step) => /unx_|USE TEMP|CORRELATED/.test(step));
      same(plan, ['SEARCH unx_runs USING INDEX unx_runs_round (round=? AND account=? AND rowid>? AND rowid<?)'], `${what}: the plan of a member's XP`);
      const rows = query.replace(/^SELECT .*? AS xp/, 'SELECT COUNT(*) AS n').replace(/\s+AND character IN \(SELECT value FROM json_each\(\?\)\)/, '');
      expect(rows !== query && !/json_each/.test(rows), `${what}: a statement this test does not know: ${query}`);
      read += get(rows, ...args.slice(0, -1)).n;
    }
    const stored = get('SELECT COUNT(*) AS n FROM unx_league_members m JOIN unx_runs r ON r.round = m.round AND r.account = m.account WHERE m.round = ? AND m.group_id = ?', round, group_id).n;
    expect(read <= stored, `${what}: ${read} missions read of the ${stored} a league has`);
  }
}
