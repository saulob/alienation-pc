// Country statistics, leagues, mission statistics and score boards behind the original UNX requests and the NpScore
// operations of the game (docs/UNX.md). The Worker is the only authority for rounds, timestamps and standings; the client
// only reports the mission it just finished. Players are the lobby's accounts.
//
// Every figure shown is derived from the stored runs and scores, joined with the character's integrity as it is now, so a
// character marked as modified later disappears from every ranking at once.

import { encounterAllows } from './encounters.js';

const DAY_MS = 24 * 3600 * 1000;

// Replacement rules where the original server's are not recoverable (docs/UNX.md); every key can be overridden by the
// Worker's ALN_RANKING_POLICY variable.
export const DEFAULT_POLICY = {
  tiers: 9,
  groupSize: 10,
  roundMs: 7 * DAY_MS,
  // A Monday 00:00 UTC; every round is seven days from here, so all clients see the same round boundaries.
  anchorMs: Date.UTC(2024, 0, 1),
  zoneShare: 0.3,
  concludedShown: 5,
  includeUnverified: false,
};
const POLICY_RANGES = {
  tiers: [1, 16], groupSize: [2, 50], roundMs: [DAY_MS, 60 * DAY_MS], anchorMs: [0, Date.UTC(2100, 0, 1)], zoneShare: [0, 0.5],
  concludedShown: [0, 20],
};

export function resolvePolicy(overrides = {}) {
  const policy = { ...DEFAULT_POLICY };
  if (!overrides || typeof overrides !== 'object') return policy;
  for (const [key, [lo, hi]] of Object.entries(POLICY_RANGES)) {
    const v = overrides[key];
    if (typeof v === 'number' && Number.isFinite(v) && v >= lo && v <= hi) policy[key] = v;
  }
  if (typeof overrides.includeUnverified === 'boolean') policy.includeUnverified = overrides.includeUnverified;
  return policy;
}

export const MISSION_LIMITS = { score: 10_000_000, kills: 100_000 };
export const SCORE_LIMITS = { boards: 14, invasionBoards: [12, 13], infoBytes: 189, maxScore: 1_000_000_000_000, page: 100 };
export const COUNTRY_SNAPSHOT_MS = 10 * 60 * 1000;
export const COUNTRY_PREVIOUS_MIN_MS = 5 * 60 * 1000;
const RUN_ID = /^[0-9a-f]{32}$/;

// Marks the UNX integrity record (unx.js) keeps per character.
const MODIFIED_MARKS = 3;
const UNKNOWN_MARK = 4;

export const COUNTERS = ['login_ok', 'login_refused', 'request_error', 'stats_accepted', 'stats_unverified', 'stats_private',
  'stats_rejected', 'stats_duplicate', 'stats_excluded', 'score_recorded', 'score_unverified', 'score_private',
  'score_rejected', 'score_duplicate', 'score_excluded', 'score_read', 'league_joined', 'bounties_served', 'bounties_rotated', 'bounties_repaired'];

export const RANKINGS_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_league_groups (id INTEGER PRIMARY KEY AUTOINCREMENT, round INTEGER NOT NULL,
     tier INTEGER NOT NULL, created INTEGER NOT NULL)`,
  `CREATE INDEX IF NOT EXISTS unx_league_groups_open ON unx_league_groups (round, tier)`,
  `CREATE TABLE IF NOT EXISTS unx_league_members (round INTEGER NOT NULL, account TEXT NOT NULL, group_id INTEGER NOT NULL,
     tier INTEGER NOT NULL, score INTEGER NOT NULL DEFAULT 0, missions INTEGER NOT NULL DEFAULT 0, joined INTEGER NOT NULL,
     PRIMARY KEY (round, account))`,
  `CREATE INDEX IF NOT EXISTS unx_league_members_group ON unx_league_members (group_id)`,
  `CREATE TABLE IF NOT EXISTS unx_country_totals (country TEXT PRIMARY KEY, score INTEGER NOT NULL DEFAULT 0,
     kills INTEGER NOT NULL DEFAULT 0, missions INTEGER NOT NULL DEFAULT 0)`,
  `CREATE TABLE IF NOT EXISTS unx_country_players (country TEXT NOT NULL, account TEXT NOT NULL, score INTEGER NOT NULL DEFAULT 0,
     kills INTEGER NOT NULL DEFAULT 0, missions INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (country, account))`,
  `CREATE TABLE IF NOT EXISTS unx_country_snapshots (taken INTEGER NOT NULL, country TEXT NOT NULL, score INTEGER NOT NULL,
     kills INTEGER NOT NULL, players INTEGER NOT NULL, PRIMARY KEY (taken, country))`,
  `CREATE TABLE IF NOT EXISTS unx_submissions (account TEXT NOT NULL, key TEXT NOT NULL, at INTEGER NOT NULL,
     PRIMARY KEY (account, key))`,
  `CREATE TABLE IF NOT EXISTS unx_scores (board INTEGER NOT NULL, account TEXT NOT NULL, score INTEGER NOT NULL,
     info TEXT NOT NULL, character TEXT NOT NULL, recorded INTEGER NOT NULL, PRIMARY KEY (board, account))`,
  `CREATE INDEX IF NOT EXISTS unx_scores_order ON unx_scores (board, score DESC, recorded)`,
  `CREATE TABLE IF NOT EXISTS unx_counters (day TEXT NOT NULL, name TEXT NOT NULL, count INTEGER NOT NULL,
     PRIMARY KEY (day, name))`,
];

// Added after the first ranking tables: one row per finished mission, identified by a run id the game port makes for it.
// unx_country_totals, unx_country_players, unx_submissions and the score column of unx_league_members are no longer used.
export const RUNS_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_runs (account TEXT NOT NULL, run TEXT NOT NULL, character TEXT NOT NULL,
     country TEXT NOT NULL, score INTEGER NOT NULL, kills INTEGER NOT NULL, round INTEGER NOT NULL, at INTEGER NOT NULL,
     PRIMARY KEY (account, run))`,
  `CREATE INDEX IF NOT EXISTS unx_runs_round ON unx_runs (round, account)`,
  `CREATE INDEX IF NOT EXISTS unx_runs_country ON unx_runs (country)`,
];

const refuse = () => ({ status: 'bad_req' });
const ok = (result) => (result === undefined ? { status: 'ok' } : { status: 'ok', result });
const isInt = (v, min, max) => Number.isInteger(v) && v >= min && v <= max;
const iso = (ms) => new Date(ms).toISOString().replace(/\.\d{3}Z$/, 'Z');
const dayOf = (ms) => new Date(ms).toISOString().slice(0, 10);
const high = (n) => Math.floor(n / 4294967296);
const low = (n) => n % 4294967296;

// verified: marked clean by the PC that watched the character being made; unknown: nobody vouched for it (every save from
// before the integrity record); modified: a cheat or an editor touched it.
export function integrityState(integrity) {
  if (integrity === null || integrity === undefined) return 'unknown';
  if ((integrity & MODIFIED_MARKS) !== 0) return 'modified';
  if ((integrity & UNKNOWN_MARK) !== 0) return 'unknown';
  return 'verified';
}

export function eligible(integrity) {
  return integrityState(integrity) !== 'modified';
}

// Zone sizes of a group of `n` players in a tier.
export function zoneSizes(n, tier, policy = DEFAULT_POLICY) {
  const share = Math.floor(n * policy.zoneShare);
  return { promote: tier >= policy.tiers - 1 ? 0 : share, demote: tier <= 0 ? 0 : share };
}

// The row renderer takes a country as the 16-bit value the game builds from a region: first character low, second high.
export function regionCode(country) {
  return /^[a-z]{2}$/.test(country ?? '') ? country.charCodeAt(0) | (country.charCodeAt(1) << 8) : 0;
}

// Splits standings (best first) into zones. Nobody without XP is promoted, and players tied across a zone's edge stay.
export function zonesOf(rows, tier, policy = DEFAULT_POLICY) {
  const sizes = zoneSizes(rows.length, tier, policy);
  let promote = rows.slice(0, sizes.promote).filter((r) => r.score > 0);
  const next = rows[sizes.promote];
  if (promote.length && next && next.score === promote[promote.length - 1].score) {
    const tied = promote[promote.length - 1].score;
    promote = promote.filter((r) => r.score !== tied);
  }
  let demote = sizes.demote ? rows.slice(rows.length - sizes.demote) : [];
  const before = rows[rows.length - sizes.demote - 1];
  if (demote.length && before && before.score === demote[0].score) {
    const tied = demote[0].score;
    demote = demote.filter((r) => r.score !== tied);
  }
  const moved = new Set([...promote, ...demote]);
  return { promote, demote, remain: rows.filter((r) => !moved.has(r)) };
}

export class Rankings {
  // sql: { all, get, run, transaction } as the lobby's host provides; now(): ms
  constructor(sql, now, policy = DEFAULT_POLICY) {
    this.sql = sql;
    this.now = now;
    this.policy = policy;
  }

  roundOf(now) {
    return Math.floor((now - this.policy.anchorMs) / this.policy.roundMs);
  }

  roundStart(round) {
    return this.policy.anchorMs + round * this.policy.roundMs;
  }

  count(name, by = 1) {
    if (!COUNTERS.includes(name)) return;
    this.sql.run(`INSERT INTO unx_counters (day, name, count) VALUES (?, ?, ?)
      ON CONFLICT(day, name) DO UPDATE SET count = count + excluded.count`, dayOf(this.now()), name, by);
  }

  profile(account) {
    return this.sql.get(`SELECT p.player_id, p.country, p.statistics, p.character, c.integrity
      FROM unx_players p LEFT JOIN unx_characters c ON c.account = p.account AND c.character = p.character
      WHERE p.account = ?`, account) ?? null;
  }

  // What the launcher's Rankings page shows about the account's own eligibility, read from the same rows the rankings use.
  // The character is never named: only its integrity state, as the game reports it at login.
  standing(account) {
    const profile = this.profile(account);
    if (!profile) return { known: false, participating: false, counted: false, integrity: 'none' };
    const state = integrityState(profile.integrity);
    const participating = profile.statistics === 1;
    const counted = participating && (state === 'verified' || (this.policy.includeUnverified && state === 'unknown'));
    return { known: true, participating, counted, integrity: profile.character ? state : 'none', country: profile.country,
      player_id: profile.player_id };
  }

  // SQL for "this row's character counts publicly": the player shares statistics and the character is verified (or, by
  // policy, merely not modified). `c` is the unx_characters row, `p` the unx_players row.
  counted() {
    const state = this.policy.includeUnverified ? '(c.integrity & 3) = 0' : 'c.integrity = 0';
    return `(p.statistics = 1 AND c.integrity IS NOT NULL AND ${state})`;
  }

  handle(att, msg) {
    switch (msg.req) {
      case 'subscribeToCountryStatsReports':
      case 'unsubscribeFromCountryStatsReports': return ok();
      case 'countryStatsReport': return ok(this.countryReport());
      case 'getCurrentLeagueGroupData': return this.leagueData(att);
      case 'joinLeague': return this.joinLeague(att);
      case 'submitMissionEndStats': return this.submitMission(att, msg);
      case 'score.record': return this.scoreRecord(att, msg);
      case 'score.board': return this.scoreBoard(att, msg);
      case 'score.range': return this.scoreRange(att, msg);
      default: return refuse();
    }
  }

  // ---- country statistics ----

  countryRows() {
    return this.sql.all(`SELECT r.country, SUM(r.score) AS score, SUM(r.kills) AS kills, COUNT(DISTINCT r.account) AS players
      FROM unx_runs r JOIN unx_players p ON p.account = r.account
      JOIN unx_characters c ON c.account = r.account AND c.character = r.character
      WHERE r.country != '' AND ${this.counted()} GROUP BY r.country ORDER BY r.country`);
  }

  // The AVERAGE XP column prints `score` and the ranking sorts by `score_ratio`, so both are the average XP per counted player;
  // the kills are the country's total.
  static stat(row) {
    const average = row.players > 0 ? row.score / row.players : 0;
    const shown = Math.floor(average);
    return { country: row.country, score_high_bits: high(shown), score_low_bits: low(shown), score_ratio: average,
      total_aliens_killed_high_bits: high(row.kills), total_aliens_killed_low_bits: low(row.kills) };
  }

  countryReport() {
    const now = this.now();
    const rows = this.countryRows();
    const newest = this.sql.get('SELECT MAX(taken) AS taken FROM unx_country_snapshots').taken;
    if (newest === null || now - newest >= COUNTRY_SNAPSHOT_MS) {
      this.sql.transaction(() => {
        for (const r of rows) {
          this.sql.run('INSERT OR REPLACE INTO unx_country_snapshots (taken, country, score, kills, players) VALUES (?, ?, ?, ?, ?)',
            now, r.country, r.score, r.kills, r.players);
        }
        this.sql.run(`DELETE FROM unx_country_snapshots WHERE taken NOT IN
          (SELECT DISTINCT taken FROM unx_country_snapshots ORDER BY taken DESC LIMIT 6)`);
      });
    }
    const report = { current_stats: { created_at: iso(now), stats: rows.map(Rankings.stat) } };
    const before = this.sql.get('SELECT MAX(taken) AS taken FROM unx_country_snapshots WHERE taken <= ?',
      now - COUNTRY_PREVIOUS_MIN_MS).taken;
    if (before !== null) {
      const old = this.sql.all('SELECT country, score, kills, players FROM unx_country_snapshots WHERE taken = ? ORDER BY country', before);
      report.previous_stats = { created_at: iso(before), stats: old.map(Rankings.stat) };
    }
    return report;
  }

  // ---- mission statistics ----

  // `msg.run` is the identity of the finished mission, made once by the game port and kept for the script's resends, so a
  // retry or a reconnection names the same run. The statistics themselves never identify a mission.
  submitMission(att, msg) {
    const profile = this.profile(att.account);
    const d = msg.data;
    if (!profile || !d || typeof d !== 'object' || typeof msg.run !== 'string' || !RUN_ID.test(msg.run) ||
        !isInt(d.score, 0, MISSION_LIMITS.score) || !isInt(d.aliens_killed ?? 0, 0, MISSION_LIMITS.kills)) {
      this.count('stats_rejected');
      return { ...refuse(), note: profile ? 'not counted: the mission data is malformed' : 'not counted: no login for this account' };
    }
    const state = integrityState(profile.integrity);
    if (state === 'modified') {
      this.count('stats_excluded');
      return { ...this.leagueData(att), note: 'not counted: the character is marked as modified' };
    }
    if (profile.statistics === 0) {
      this.count('stats_private');
      return { ...this.leagueData(att), note: 'not counted: statistics are not shared' };
    }
    const now = this.now();
    const shown = state === 'verified' || this.policy.includeUnverified;
    let duplicate = false;
    let joined = null;
    this.sql.transaction(() => {
      if (this.sql.get('SELECT 1 AS x FROM unx_runs WHERE account = ? AND run = ?', att.account, msg.run)) {
        duplicate = true;
        return;
      }
      this.sql.run(`INSERT INTO unx_runs (account, run, character, country, score, kills, round, at)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?)`, att.account, msg.run, profile.character, profile.country, d.score, d.aliens_killed ?? 0,
      this.roundOf(now), now);
      if (shown) joined = this.enroll(att.account, now);
    });
    this.count(duplicate ? 'stats_duplicate' : shown ? 'stats_accepted' : 'stats_unverified');
    return { ...this.leagueData(att), note: this.missionNote(duplicate, shown, profile.country, now, joined) };
  }

  // Why a finished mission did or did not count, for the client's log.
  missionNote(duplicate, shown, country, now, joined) {
    if (duplicate) return 'already counted (a resend)';
    if (!shown) return 'saved but not counted: the character is not verified, so it takes no part in the country statistics or a league';
    const where = country ? `country ${country}` : 'no country chosen, so not in the country statistics';
    const member = joined?.created ? `; league membership created in tier ${joined.tier}` : '';
    return `counted: league round ${this.roundOf(now)}, ${where}${member}`;
  }

  // A character that has just become verified: the runs it already played in the running round count from now on (the
  // standings and the country figures are derived), but only a submission used to create the league membership.
  adopt(account, character, now) {
    const profile = this.profile(account);
    if (!profile || profile.character !== character || profile.statistics === 0 || integrityState(profile.integrity) !== 'verified') return '';
    const round = this.roundOf(now);
    if (!this.sql.get('SELECT 1 AS x FROM unx_runs WHERE account = ? AND character = ? AND round = ?', account, character, round)) return '';
    const joined = this.enroll(account, now);
    return joined.created ? `league membership created in tier ${joined.tier} for its stored mission` : `in league round ${round}`;
  }

  // ---- leagues ----

  // The tier a player starts a round in: promoted or demoted by the last round they played, however long ago; sitting
  // rounds out changes nothing.
  nextTier(account, round) {
    const last = this.sql.get('SELECT round, group_id, tier FROM unx_league_members WHERE account = ? AND round < ? ORDER BY round DESC LIMIT 1',
      account, round);
    if (!last) return 0;
    const zones = zonesOf(this.standings(last.group_id, last.round), last.tier, this.policy);
    if (zones.promote.some((r) => r.account === account)) return Math.min(this.policy.tiers - 1, last.tier + 1);
    if (zones.demote.some((r) => r.account === account)) return Math.max(0, last.tier - 1);
    return last.tier;
  }

  // Best first: XP of the counted runs of the round, then who joined first. Equal XP shares a place in the zone rules.
  standings(groupId, round) {
    return this.sql.all(`SELECT m.account, p.player_id, p.country, a.name, m.joined,
      COALESCE((SELECT SUM(r.score) FROM unx_runs r JOIN unx_characters c ON c.account = r.account AND c.character = r.character
        WHERE r.account = m.account AND r.round = m.round AND ${this.counted()}), 0) AS score
      FROM unx_league_members m JOIN unx_players p ON p.account = m.account JOIN accounts a ON a.account = m.account
      WHERE m.group_id = ? AND m.round = ?
      ORDER BY score DESC, m.joined ASC, m.account ASC`, groupId, round);
  }

  enroll(account, now) {
    const round = this.roundOf(now);
    const existing = this.sql.get('SELECT group_id, tier FROM unx_league_members WHERE round = ? AND account = ?', round, account);
    if (existing) return { round, ...existing, created: false };
    const tier = this.nextTier(account, round);
    let group = this.sql.get(`SELECT g.id FROM unx_league_groups g WHERE g.round = ? AND g.tier = ?
      AND (SELECT COUNT(*) FROM unx_league_members m WHERE m.group_id = g.id) < ? ORDER BY g.id LIMIT 1`, round, tier, this.policy.groupSize);
    if (!group) {
      this.sql.run('INSERT INTO unx_league_groups (round, tier, created) VALUES (?, ?, ?)', round, tier, now);
      group = this.sql.get('SELECT MAX(id) AS id FROM unx_league_groups');
    }
    this.sql.run('INSERT INTO unx_league_members (round, account, group_id, tier, score, missions, joined) VALUES (?, ?, ?, ?, 0, 0, ?)',
      round, account, group.id, tier, now);
    this.count('league_joined');
    return { round, group_id: group.id, tier, created: true };
  }

  leagueView(groupId, tier, round) {
    const zones = zonesOf(this.standings(groupId, round), tier, this.policy);
    const entry = (r) => ({ id: r.player_id ?? 0, user_id: r.name ?? '', country: regionCode(r.country), score: Math.min(r.score, 0xffffffff) });
    return { id: groupId, tier_index: tier, starts_at: iso(this.roundStart(round)), end_time: iso(this.roundStart(round + 1)),
      members_promote: zones.promote.map(entry), members_remain: zones.remain.map(entry), members_demote: zones.demote.map(entry) };
  }

  leagueData(att) {
    const round = this.roundOf(this.now());
    const result = {};
    const current = this.sql.get('SELECT group_id, tier FROM unx_league_members WHERE round = ? AND account = ?', round, att.account);
    if (current) result.current = this.leagueView(current.group_id, current.tier, round);
    const past = this.sql.all(`SELECT round, group_id, tier FROM unx_league_members WHERE account = ? AND round < ?
      ORDER BY round DESC LIMIT ?`, att.account, round, this.policy.concludedShown);
    result.concluded = past.map((m) => this.leagueView(m.group_id, m.tier, m.round));
    return ok(result);
  }

  joinLeague(att) {
    const profile = this.profile(att.account);
    if (!profile) return refuse();
    const state = integrityState(profile.integrity);
    if (profile.statistics !== 0 && (state === 'verified' || (this.policy.includeUnverified && state === 'unknown'))) {
      this.sql.transaction(() => this.enroll(att.account, this.now()));
    }
    return this.leagueData(att);
  }

  // ---- score boards (NpScore) ----

  validBoard(board) {
    return isInt(board, 0, SCORE_LIMITS.boards - 1);
  }

  scope(msg, att) {
    return msg.friends === true
      ? { sql: ' AND s.account IN (SELECT friend FROM friends WHERE account = ? UNION SELECT ?)', args: [att.account, att.account] }
      : { sql: '', args: [] };
  }

  // `s` the score row, `c` its character, `p` its player.
  from() {
    return `FROM unx_scores s JOIN unx_players p ON p.account = s.account
      JOIN unx_characters c ON c.account = s.account AND c.character = s.character`;
  }

  scoreRecord(att, msg) {
    const profile = this.profile(att.account);
    if (!profile || !this.validBoard(msg.board) || !isInt(msg.score, 0, SCORE_LIMITS.maxScore)) {
      this.count('score_rejected');
      return refuse();
    }
    const info = typeof msg.info === 'string' ? msg.info : '';
    if (!/^[A-Za-z0-9+/]{0,260}={0,2}$/.test(info) || Math.floor((info.length * 3) / 4) > SCORE_LIMITS.infoBytes + 3) {
      this.count('score_rejected');
      return refuse();
    }
    const state = integrityState(profile.integrity);
    if (state === 'modified') {
      this.count('score_excluded');
      return ok({ recorded: false, excluded: true });
    }
    if (!encounterAllows(this.sql, this.now(), att.account, msg.board)) {
      this.count('score_rejected');
      return ok({ recorded: false, encounter: false });
    }
    if (profile.statistics === 0) {
      this.count('score_private');
      return ok({ recorded: false, private: true });
    }
    const best = this.sql.get('SELECT score, info FROM unx_scores WHERE board = ? AND account = ?', msg.board, att.account);
    if (best && best.score >= msg.score) {
      this.count(best.score === msg.score && best.info === info ? 'score_duplicate' : 'score_rejected');
      return ok({ recorded: false, rank: this.rankOf(msg.board, att.account) });
    }
    this.sql.run(`INSERT INTO unx_scores (board, account, score, info, character, recorded) VALUES (?, ?, ?, ?, ?, ?)
      ON CONFLICT(board, account) DO UPDATE SET score = excluded.score, info = excluded.info,
        character = excluded.character, recorded = excluded.recorded`,
    msg.board, att.account, msg.score, info, profile.character, this.now());
    const shown = state === 'verified' || this.policy.includeUnverified;
    this.count(shown ? 'score_recorded' : 'score_unverified');
    return ok({ recorded: true, rank: shown ? this.rankOf(msg.board, att.account) : 0, verified: state === 'verified' });
  }

  // 1 + the number of counted players with a better score; ties share a rank. 0 when the player is not on the board.
  rankOf(board, account) {
    const own = this.sql.get(`SELECT s.score ${this.from()} WHERE s.board = ? AND s.account = ? AND ${this.counted()}`, board, account);
    if (!own) return 0;
    return 1 + this.sql.get(`SELECT COUNT(*) AS n ${this.from()} WHERE s.board = ? AND s.score > ? AND ${this.counted()}`,
      board, own.score).n;
  }

  scoreBoard(att, msg) {
    if (!this.validBoard(msg.board)) return refuse();
    this.count('score_read');
    const scope = this.scope(msg, att);
    const base = `${this.from()} WHERE s.board = ?${scope.sql} AND ${this.counted()}`;
    const total = this.sql.get(`SELECT COUNT(*) AS n ${base}`, msg.board, ...scope.args).n;
    const own = this.sql.get(`SELECT s.score, s.recorded, s.info, a.name ${this.from()} JOIN accounts a ON a.account = s.account
      WHERE s.board = ? AND s.account = ? AND ${this.counted()}`, msg.board, att.account);
    let ownIndex = -1;
    if (own) {
      ownIndex = this.sql.get(`SELECT COUNT(*) AS n ${base} AND (s.score > ? OR (s.score = ? AND s.recorded < ?)
        OR (s.score = ? AND s.recorded = ? AND s.account < ?))`, msg.board, ...scope.args, own.score, own.score, own.recorded,
      own.score, own.recorded, att.account).n;
    }
    const result = { entry_count: total, own_index: ownIndex };
    if (own) {
      result.own = { rank: this.rankOf(msg.board, att.account), name: own.name, score: own.score, info: own.info, time: own.recorded };
    }
    return ok(result);
  }

  scoreRange(att, msg) {
    if (!this.validBoard(msg.board) || !isInt(msg.start, 0, 1_000_000) || !isInt(msg.count, 1, SCORE_LIMITS.page)) return refuse();
    this.count('score_read');
    const scope = this.scope(msg, att);
    const rows = this.sql.all(`SELECT s.account, s.score, s.info, s.recorded, a.name ${this.from()}
      JOIN accounts a ON a.account = s.account WHERE s.board = ?${scope.sql} AND ${this.counted()}
      ORDER BY s.score DESC, s.recorded ASC, s.account ASC LIMIT ? OFFSET ?`, msg.board, ...scope.args, msg.count, msg.start);
    const entries = rows.map((r, i) => {
      const better = this.sql.get(`SELECT COUNT(*) AS n ${this.from()} WHERE s.board = ? AND s.score > ?${scope.sql} AND ${this.counted()}`,
        msg.board, r.score, ...scope.args).n;
      return { index: msg.start + i, rank: better + 1, name: r.name, score: r.score, info: r.info, date: iso(r.recorded),
        time: r.recorded };
    });
    const total = this.sql.get(`SELECT COUNT(*) AS n ${this.from()} WHERE s.board = ?${scope.sql} AND ${this.counted()}`,
      msg.board, ...scope.args).n;
    return ok({ entries, total });
  }

  // ---- administration ----

  summary() {
    const now = this.now();
    const since = dayOf(now - 29 * DAY_MS);
    const today = dayOf(now);
    const totals = Object.fromEntries(COUNTERS.map((name) => [name, { today: 0, month: 0 }]));
    for (const r of this.sql.all('SELECT day, name, count FROM unx_counters WHERE day >= ?', since)) {
      if (!totals[r.name]) continue;
      totals[r.name].month += r.count;
      if (r.day === today) totals[r.name].today += r.count;
    }
    const round = this.roundOf(now);
    const groups = this.sql.all(`SELECT g.tier, COUNT(DISTINCT g.id) AS groups, COUNT(m.account) AS players FROM unx_league_groups g
      LEFT JOIN unx_league_members m ON m.group_id = g.id WHERE g.round = ? GROUP BY g.tier ORDER BY g.tier`, round);
    const board = (lo, hi) => this.sql.get(`SELECT COUNT(*) AS n ${this.from()} WHERE s.board BETWEEN ? AND ? AND ${this.counted()}`, lo, hi).n;
    return {
      players: this.sql.get('SELECT COUNT(*) AS n FROM unx_players').n,
      players_24h: this.sql.get('SELECT COUNT(*) AS n FROM unx_players WHERE last_login >= ?', now - DAY_MS).n,
      countries: this.sql.get('SELECT COUNT(DISTINCT country) AS n FROM unx_players WHERE country != ?', '').n,
      country_entries: this.countryRows().length,
      counted_runs: this.sql.get(`SELECT COUNT(*) AS n FROM unx_runs r JOIN unx_players p ON p.account = r.account
        JOIN unx_characters c ON c.account = r.account AND c.character = r.character WHERE ${this.counted()}`).n,
      stored_runs: this.sql.get('SELECT COUNT(*) AS n FROM unx_runs').n,
      ark_ship_normal: board(0, 5),
      ark_ship_hardcore: board(6, 11),
      invasion: board(12, 13),
      stored_scores: this.sql.get('SELECT COUNT(*) AS n FROM unx_scores').n,
      league: {
        round, starts_at: iso(this.roundStart(round)), ends_at: iso(this.roundStart(round + 1)),
        participants: groups.reduce((n, g) => n + g.players, 0),
        groups_by_tier: Array.from({ length: this.policy.tiers }, (_, tier) => groups.find((g) => g.tier === tier)?.groups ?? 0),
      },
      unverified_saves: this.sql.get('SELECT COUNT(*) AS n FROM unx_characters WHERE (integrity & ?) != 0 AND (integrity & ?) = 0',
        UNKNOWN_MARK, MODIFIED_MARKS).n,
      excluded_saves: this.sql.get('SELECT COUNT(*) AS n FROM unx_characters WHERE (integrity & ?) != 0', MODIFIED_MARKS).n,
      policy: { tiers: this.policy.tiers, group_size: this.policy.groupSize, include_unverified: this.policy.includeUnverified },
      counters: totals,
    };
  }
}
