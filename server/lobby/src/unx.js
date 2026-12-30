// The original UNX Global Matrix requests, served for the game's virtual endpoint (docs/UNX.md). The game process decodes
// the original wire protocol and forwards each supported request here as `unx.request` {req, data, client, build}; this
// module answers {status: "ok" | "bad_req", result}. Players are the lobby's accounts: nothing here has its own identity.

import { SCORE_LIMITS, Rankings, DEFAULT_POLICY } from './rankings.js';
import { Bounties } from './bounties.js';
import { Recoveries, INTEGRITY_NOW, RECOVERIES, knowsCauses, reportedMark } from './recovery.js';

export const UNX_VERSION = 2;
// The original requests served here, and the score board operations of the game's NpScore library.
export const UNX_REQUESTS = ['login', 'updateOwnPlayerData', 'getOtherPlayerData', 'getGlobalStats',
  'subscribeToCountryStatsReports', 'unsubscribeFromCountryStatsReports', 'countryStatsReport',
  'getCurrentLeagueGroupData', 'joinLeague', 'submitMissionEndStats', 'score.record', 'score.board', 'score.range', 'getBounties'];

// The online-mission service (online_missions.js), served beside them for the same connection.
export const ONLINE_MISSION_REQUESTS = ['createOnlineMission', 'updateOnlineMission', 'joinOnlineMission', 'leaveOnlineMission',
  'startViewingOnlineMissions', 'stopViewingOnlineMissions'];

// What the Worker tells the client it offers; the client starts its login only when this is present.
export const UNX_CAPABILITY = { version: UNX_VERSION, requests: [...UNX_REQUESTS, ...ONLINE_MISSION_REQUESTS] };

// Character integrity (docs/UNX.md): marks are only ever added, per character, and a character nobody has proved clean
// carries UNKNOWN. Only a character with no mark at all may take part in competitive services. The marks of version 0.3.0
// are the one exception (recovery.js).
export const INTEGRITY = { cheat: 1, editor: 2, unknown: 4 };
const INTEGRITY_MASK = 7;

export const UNX_LIMITS = {
  characterChars: 96,
  armorChars: 32,
  modeChars: 16,
  maxLevel: 1000,
  playersPerRead: 16,
  charactersPerAccount: 64,
};

const CHARACTER_ID = /^[^\u0000-\u001f\u007f]{1,96}$/u;
const COUNTRY = /^[a-z]{2}$/;

export const UNX_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_players (player_id INTEGER PRIMARY KEY AUTOINCREMENT, account TEXT NOT NULL UNIQUE,
     country TEXT NOT NULL DEFAULT '', statistics INTEGER NOT NULL DEFAULT 1, character TEXT NOT NULL DEFAULT '',
     first_login INTEGER NOT NULL, last_login INTEGER NOT NULL, logins INTEGER NOT NULL DEFAULT 0,
     build TEXT NOT NULL DEFAULT '')`,
  `CREATE TABLE IF NOT EXISTS unx_characters (account TEXT NOT NULL, character TEXT NOT NULL, armor TEXT NOT NULL,
     mode TEXT NOT NULL, level INTEGER NOT NULL, paragon INTEGER NOT NULL, integrity INTEGER NOT NULL,
     first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL, PRIMARY KEY (account, character))`,
];

// Added after the first release: set once the player has chosen their country explicitly, so a login never decides it again.
export const PROFILE_MIGRATION = [
  `ALTER TABLE unx_players ADD COLUMN profile_set INTEGER NOT NULL DEFAULT 0`,
];

// Answers a request about a character nobody knows: the client treats its connection as lost, so the game signs in again.
export const SIGN_IN_AGAIN = Object.freeze({ status: 'bad_req' });

const refuse = () => ({ status: 'bad_req' });
const ok = (result) => (result === undefined ? { status: 'ok' } : { status: 'ok', result });
const isInt = (v, min, max) => Number.isInteger(v) && v >= min && v <= max;
// The game keys its player cache (player_info_add/get) by string ids only: another player's id goes out as a decimal
// string, and comes back either way (a league member's number, a squad member's string).
export const wirePlayerId = (id) => String(id);
const playerIdOf = (v) => {
  const n = typeof v === 'string' && /^[1-9][0-9]{0,9}$/.test(v) ? Number(v) : v;
  return isInt(n, 1, 0x7fffffff) ? n : null;
};
// The game's own values are not all strings or whole numbers (an armor code may be a number, a level a float).
const word = (v, max) => {
  const raw = typeof v === 'string' ? v : typeof v === 'number' && Number.isFinite(v) ? String(v) : '';
  return raw.toLowerCase().replace(/[^a-z0-9_]/g, '_').slice(0, max);
};
const count = (v, max) => (typeof v === 'number' && Number.isFinite(v) ? Math.min(max, Math.max(0, Math.trunc(v))) : 0);

// The integrity flags a client reports: -1 (not known on this PC) is UNKNOWN, a value outside the mask is a malformed one.
export function integrityOf(reported) {
  if (reported === undefined || reported === null || reported === -1) return INTEGRITY.unknown;
  if (!isInt(reported, 0, INTEGRITY_MASK)) return null;
  return reported;
}

// The stored flags after a login reports `reported`. Modified marks (1, 2) are only ever added; unknown (4) is only a lack
// of knowledge, so a report of a clean character lifts it, and a clean character is not made unknown by a PC that never
// saw it created. A stored flag this Worker does not know stays.
export function mergeIntegrity(stored, reported) {
  const foreign = stored & ~INTEGRITY_MASK;
  if (foreign) return foreign | mergeIntegrity(stored & INTEGRITY_MASK, reported);
  const modified = (stored | reported) & 3;
  if (modified) return modified | ((stored | reported) & INTEGRITY.unknown);
  return stored & reported & INTEGRITY.unknown;
}

// The eight hex digits the game prints for a character (src/unx/unx_integrity.cpp short_id), so both logs name it alike.
export function shortId(character) {
  let h = 0x811c9dc5;
  for (const byte of new TextEncoder().encode(character)) h = Math.imul(h ^ byte, 0x01000193) >>> 0;
  return h.toString(16).padStart(8, '0');
}

function loginNote(id, { before, after, state, grant }, league) {
  const tag = `character ${shortId(id)}`;
  let text;
  if (state === 'unsettled') text = `${tag} was recovered, but this game still has a mark of version 0.3.0 for it, so its missions are not counted here`;
  else if (grant) text = `${tag} was recovered from a mark of version 0.3.0 and is ${after === 0 ? 'verified: its missions count from now on' : after === INTEGRITY.unknown ? 'unknown, as before the mark: its missions are saved but not counted' : 'still marked modified by an editor'}`;
  else if (after & ~INTEGRITY.unknown) text = `${tag} is marked modified, so its missions are saved but not counted`;
  else if (after & INTEGRITY.unknown) text = `${tag} is unknown (this PC did not see it created), so its missions are saved but not counted`;
  else if (before === null) text = `${tag} is verified, so its missions count`;
  else if (before & INTEGRITY.unknown) text = `${tag} became verified (it was unknown), so its missions count`;
  else text = `${tag} is verified, so its missions count`;
  return league ? `${text}; ${league}` : text;
}

export function competitive(integrity) {
  return integrity === 0;
}

export class Unx {
  // sql: { all, get, run, transaction } as the lobby's host provides; now(): ms; seated(account): the login of its seat
  constructor(sql, now, policy = DEFAULT_POLICY, seated = () => undefined) {
    this.sql = sql;
    this.now = now;
    this.seated = seated;
    this.rankings = new Rankings(sql, now, policy);
    this.recoveries = new Recoveries(sql, mergeIntegrity, SCORE_LIMITS.boards);
    this.bounties = new Bounties(sql, now, (name, by) => this.rankings.count(name, by));
  }

  // att: the lobby socket's attachment (account decided by hello); msg: {req, data, client}
  handle(att, msg) {
    if (!msg || typeof msg.req !== 'string') return refuse();
    switch (msg.req) {
      case 'login': return this.login(att, msg);
      case 'updateOwnPlayerData': return this.update(att, msg);
      case 'getOtherPlayerData': return this.others(msg);
      case 'getGlobalStats': return this.globalStats();
      case 'getBounties': return this.bounties.get();
      default: return UNX_REQUESTS.includes(msg.req) ? this.answer(att, msg) : refuse();
    }
  }

  answer(att, msg) {
    try {
      return this.rankings.handle(att, msg);
    } catch (error) {
      this.rankings.count('request_error');
      throw error;
    }
  }

  client(msg) {
    const c = msg.client && typeof msg.client === 'object' ? msg.client : {};
    const country = typeof c.country === 'string' && COUNTRY.test(c.country.toLowerCase()) ? c.country.toLowerCase() : '';
    const integrity = integrityOf(c.integrity);
    return { country, statistics: c.statistics !== false, integrity, mark: reportedMark(c, integrity),
      updated: knowsCauses(c) };
  }

  login(att, msg) {
    const c = msg.data?.character;
    if (!c || typeof c !== 'object') return this.refused();
    const id = c.id;
    if (typeof id !== 'string' || !CHARACTER_ID.test(id)) return this.refused();
    const armor = word(c.armor, UNX_LIMITS.armorChars) || 'unknown';
    const mode = word(c.game_mode, UNX_LIMITS.modeChars) || 'normal';
    const level = count(c.level, UNX_LIMITS.maxLevel);
    const paragon = count(c.paragon_level, UNX_LIMITS.maxLevel);
    const client = this.client(msg);
    if (client.integrity === null) return this.refused();
    const build = typeof msg.build === 'string' && /^CUSA\d{5}-\d{1,2}\.\d{2}$/.test(msg.build) ? msg.build : '';
    const now = this.now();
    let playerId = 0;
    let hero = 0;
    let shared = null;
    const row = this.recoveries.find(att.account, id);
    const ruling = this.recoveries.decide(att.account, id, row, client);
    const { before, after, grant, unsettled } = ruling;
    const stored = row ? mergeIntegrity(row.integrity, client.integrity) : client.integrity;
    if (ruling.hides) this.rankings.countries.catchUp(); // what is hidden has to be summed first, whichever Worker comes next
    this.sql.transaction(() => {
      let known;
      const player = this.sql.get('SELECT player_id, statistics FROM unx_players WHERE account = ?', att.account);
      shared = player?.statistics ?? null;
      if (!row) ({ known } = this.sql.get('SELECT COUNT(*) AS known FROM unx_characters WHERE account = ?', att.account));
      if (known >= UNX_LIMITS.charactersPerAccount) return;
      this.sql.run(`INSERT INTO unx_players (account, country, statistics, character, first_login, last_login, logins, build)
        VALUES (?, ?, ?, ?, ?, ?, 1, ?)
        ON CONFLICT(account) DO UPDATE SET
          country = CASE WHEN unx_players.profile_set = 0 AND unx_players.country = '' THEN excluded.country
                         ELSE unx_players.country END,
          statistics = excluded.statistics,
          character = excluded.character, last_login = excluded.last_login, logins = logins + 1, build = excluded.build`,
      att.account, client.country, client.statistics ? 1 : 0, id, now, now, build);
      this.sql.run(`INSERT INTO unx_characters (account, character, armor, mode, level, paragon, integrity, first_seen, last_seen)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(account, character) DO UPDATE SET armor = excluded.armor, mode = excluded.mode,
          level = excluded.level, paragon = excluded.paragon, integrity = excluded.integrity,
          last_seen = excluded.last_seen`,
      att.account, id, armor, mode, level, paragon, stored, now, now);
      if (ruling.write) this.recoveries.store(att.account, id, ruling, now);
      if (ruling.hides) this.rankings.countries.hide(att.account, id);
      [playerId, hero] = [player?.player_id, row?.row];
      if (playerId && hero) return;
      ({ playerId, hero } = this.sql.get(`SELECT p.player_id AS playerId, c.rowid AS hero FROM unx_players p
        JOIN unx_characters c ON c.account = p.account AND c.character = p.character WHERE p.account = ?`, att.account));
    });
    if (!playerId) return this.refused();
    if (att.hero?.row !== hero) att.hero = { row: hero, since: now };
    att.hero = { row: hero, since: att.hero.since, ...(unsettled && { unsettled: true }) };
    if (ruling.hides || (before !== null && before !== after) || (shared !== null && (shared === 1) !== client.statistics)) this.rankings.countries.changed();
    this.rankings.count('login_ok');
    if (grant) this.rankings.count('character_recovered');
    if (unsettled) this.rankings.count('character_unsettled');
    const verified = after === 0 && !unsettled;
    // Whatever a recovery hides was all it had.
    const league = verified && client.statistics && !ruling.hides ? this.rankings.adopt(att.account, id, now, row?.runs_after ?? 0) : '';
    return { ...ok({ id: playerId }), note: loginNote(id, ruling, league),
      ...(client.updated && { time: now, ...(ruling.state && { recovery: { state: ruling.state, verified } }) }) };
  }

  // The player's stored online profile: the Worker is its only authority, a login never clears it.
  profile(account) {
    const row = this.sql.get('SELECT country, profile_set FROM unx_players WHERE account = ?', account);
    return { country: row ? row.country : '', chosen: Boolean(row && row.profile_set) };
  }

  // Only an explicit choice changes or clears the country; '' clears it.
  setCountry(account, country) {
    if (typeof country !== 'string' || (country !== '' && !COUNTRY.test(country))) return null;
    const now = this.now();
    this.sql.run(`INSERT INTO unx_players (account, country, profile_set, first_login, last_login, logins)
      VALUES (?, ?, 1, ?, ?, 0)
      ON CONFLICT(account) DO UPDATE SET country = excluded.country, profile_set = 1`, account, country, now, now);
    return { country };
  }

  // The launcher's Share statistics switch, for a player the game has already registered; it never creates a row.
  setStatistics(account, wanted) {
    const known = this.sql.get('SELECT statistics FROM unx_players WHERE account = ? AND logins > 0', account);
    if (known) this.sql.run('UPDATE unx_players SET statistics = ? WHERE account = ?', wanted ? 1 : 0, account);
    if (known && (known.statistics === 1) !== wanted) this.rankings.countries.changed();
    return { statistics: wanted, stored: Boolean(known) };
  }

  refused() {
    this.rankings.count('login_refused');
    return refuse();
  }

  update(att, msg) {
    const c = msg.data?.character;
    if (!c || typeof c !== 'object') return refuse();
    if (!isInt(c.level, 0, UNX_LIMITS.maxLevel) || !isInt(c.paragon_level ?? 0, 0, UNX_LIMITS.maxLevel)) return refuse();
    const player = this.rankings.playing(att, msg);
    if (!player) return this.rankings.nobody(att, msg).reason === 'login_required' ? SIGN_IN_AGAIN : refuse();
    this.sql.run(`UPDATE unx_characters SET level = ?, paragon = ?, last_seen = ? WHERE account = ? AND character = ?
      AND (level != ? OR paragon != ?)`, c.level, c.paragon_level ?? 0, this.now(), att.account, player.character,
    c.level, c.paragon_level ?? 0);
    return ok();
  }

  others(msg) {
    const asked = msg.data?.ids;
    const ids = Array.isArray(asked) ? asked.map(playerIdOf) : null;
    if (!ids || ids.length > UNX_LIMITS.playersPerRead || ids.includes(null)) return refuse();
    const out = [];
    for (const id of new Set(ids)) {
      const p = this.sql.get(`SELECT p.player_id, p.account, p.country, a.name, c.armor, c.level, c.paragon FROM unx_players p
        JOIN accounts a ON a.account = p.account JOIN unx_characters c ON c.account = p.account AND c.character = p.character
        WHERE p.player_id = ? AND p.statistics = 1`, id);
      if (!p) continue;
      const seat = this.seated(p.account);
      if (seat) Object.assign(p, this.sql.get('SELECT armor, level, paragon FROM unx_characters WHERE account = ? AND rowid = ?', p.account, seat.row));
      out.push({ id: wirePlayerId(p.player_id), user_id: p.name, country: p.country || 'xx',
        character: { armor: p.armor, level: p.level, paragon_level: p.paragon } });
    }
    return ok(out);
  }

  globalStats() {
    const n = this.sql.get("SELECT COUNT(*) AS n FROM unx_players WHERE statistics = 1 AND character != ''").n;
    // No kill totals or per-country records: the game's mission statistics are not collected yet.
    return ok({ player_count: n, countries: [] });
  }

  // The integrity of one of an account's characters, for services that rank players: unknown for a character never seen.
  integrity(account, character) {
    const row = this.sql.get(`SELECT ${INTEGRITY_NOW} AS integrity FROM unx_characters c ${RECOVERIES} WHERE c.account = ? AND c.character = ?`, account, character);
    return row ? row.integrity : INTEGRITY.unknown;
  }
}
