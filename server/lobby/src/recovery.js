// The one recovery of characters that version 0.3.0 marked without a cheat (docs/UNX.md, Recovery of the marks of version
// 0.3.0). What is decided is kept beside unx_characters, whose own flags stay marked: a Worker from before this one, deployed
// again, goes on hiding what was hidden.
const CHEAT = 1;
const EDITOR = 2;
const UNKNOWN = 4;
const ZONES_MS = 14 * 3600 * 1000; // how far a computer's own date can be ahead of the Worker's
const OPENED = 'recovery_opened';

// granted: when it was recovered, 0 for a character whose cheat was known first; integrity: the flags that count since;
// runs_after, scores_from: what is older stays hidden; unsettled: its last login still had a mark nobody can explain.
export const RECOVERY_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_recoveries (account TEXT NOT NULL, character TEXT NOT NULL, granted INTEGER NOT NULL,
     integrity INTEGER NOT NULL, runs_after INTEGER NOT NULL DEFAULT 0, scores_from INTEGER NOT NULL DEFAULT 0,
     unsettled INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (account, character))`,
  (sql, now) => sql.run('INSERT OR IGNORE INTO meta (k, v) VALUES (?, ?)', OPENED, String(now)),
];

// SQL beside a row `c` of unx_characters: `x` what was decided, the flags that count, and which scores `s` may be shown.
export const RECOVERIES = 'LEFT JOIN unx_recoveries x ON x.account = c.account AND x.character = c.character';
export const INTEGRITY_NOW = 'COALESCE(x.integrity, c.integrity)';
export const SHOWN_SCORE = 's.recorded >= COALESCE(x.scores_from, 0)';

// The mark a login reports: '' none, 'cheat' one with a known cause, 'legacy' one of version 0.3.0, 'late' one that version
// made after the computer knew of the recovery, 'old' any mark of a client that cannot say.
export function reportedMark(client, integrity) {
  if (!(integrity & CHEAT)) return '';
  if (!knowsCauses(client)) return 'old';
  return client.mark === 'legacy' || client.mark === 'late' ? client.mark : 'cheat';
}
export const knowsCauses = (client) => Number.isInteger(client.integrity_rule) && client.integrity_rule >= 2;

// The day the game made a character, from its id "<number>-<ISO time>-<online name>"; '' when it has none.
export function createdOn(character) {
  const day = /^-?\d+-(\d{4}-\d\d-\d\d)T\d\d:\d\d/.exec(character)?.[1] ?? '';
  return Number.isNaN(Date.parse(day)) ? '' : day;
}

// Whether this connection's old mark counts against the character: of its own login, else of the character's last one.
export function unsettledBy(hero, row) {
  return hero?.row === row.row ? Boolean(hero.unsettled) : row.unsettled === 1;
}

// When what a request reports began, by this Worker's clock: the game says it so (`began`), or for how long it has gone on
// (`age`) while no login was answered yet. Undefined for version 0.3.0, which says neither.
const time = (value) => (Number.isSafeInteger(value) && value >= 0 ? value : undefined);
export function beganAt({ began, age }, now) {
  return time(began) ?? (time(age) === undefined ? undefined : now - age);
}

// Why a mission or score of a recovered character does not count: it began before the recovery, or nobody knows when.
export function tooEarly({ granted }, msg, now) {
  const began = granted ? beganAt(msg, now) : 0;
  if (began === undefined) return 'start_unknown';
  return began < (granted ?? 0) ? 'before_recovery' : '';
}

export class Recoveries {
  // merge(stored, reported): how the flags of two reports combine; boards: how many score boards there are
  constructor(sql, merge, boards) {
    this.sql = sql;
    this.merge = merge;
    // Naming the boards finds a character's scores by the primary key.
    this.scores = `unx_scores WHERE board IN (${[...Array(boards).keys()]}) AND account = ?1 AND character = ?2`;
  }

  find(account, character) {
    return this.sql.get(`SELECT c.rowid AS row, c.integrity, c.first_seen, x.integrity AS decided, x.granted, x.runs_after, x.unsettled
      FROM unx_characters c ${RECOVERIES} WHERE c.account = ? AND c.character = ?`, account, character);
  }

  // Only characters from before the recovery began, however late they come: known to the Worker by then, or dated so.
  eligible(character, row) {
    const opened = Number(this.sql.get('SELECT v FROM meta WHERE k = ?', OPENED)?.v ?? NaN);
    if (!Number.isFinite(opened)) return false;
    const created = createdOn(character);
    return row?.first_seen <= opened || (created !== '' && created <= new Date(opened + ZONES_MS).toISOString().slice(0, 10));
  }

  // The Worker's own proof. A marked character has missions or scores only from when it had no mark, and flags without
  // UNKNOWN then mean verified.
  wasVerified(account, character, stored) {
    if (stored === null || (stored & UNKNOWN)) return false;
    if (!(stored & CHEAT)) return true;
    return Boolean(this.sql.get(`SELECT 1 AS x WHERE EXISTS (SELECT 1 FROM unx_runs WHERE account = ?1 AND character = ?2)
      OR EXISTS (SELECT 1 FROM ${this.scores})`, account, character));
  }

  // What a login makes of a character: the flags that count `before` and `after` it, `write` when a decision changes,
  // `unsettled` when this connection's missions wait. row: find(); said: {integrity, mark, updated}
  decide(account, character, row, said) {
    const stored = row ? row.integrity : null;
    const decided = row?.decided ?? null;
    const granted = row?.granted ?? 0;
    const before = decided ?? stored;
    // Nobody's word makes a recovered character verified.
    const merged = before === null ? said.integrity : this.merge(before, said.integrity) | (granted ? before & UNKNOWN : 0);
    const settled = (after, state = '') => ({ before, after, state, unsettled: false,
      write: decided !== null && (after !== decided || row.unsettled !== 0) });

    if (said.mark === 'cheat' || (said.mark === 'late' && !granted)) return { ...settled(merged, 'marked'), write: merged !== decided };
    if (granted && said.mark) {
      const after = before | (said.integrity & EDITOR);
      if (after & CHEAT) return settled(after, 'marked');
      if (said.mark === 'legacy') return settled(after, 'recovered');
      return { before, after, state: 'unsettled', unsettled: true, write: after !== decided || row.unsettled !== 1 };
    }
    const legacy = decided === null && said.updated && (said.mark !== '' || (stored & CHEAT) !== 0);
    // An updated computer keeps that it knows of the recovery: a mark version 0.3.0 makes there later is a new one.
    if (!legacy) return settled(merged, granted && said.updated && !(merged & CHEAT) ? 'recovered' : '');
    if (!this.eligible(character, row)) return settled(merged, 'refused');
    return { before, after: this.recovered(account, character, stored, said), state: 'recovered', unsettled: false,
      write: true, grant: true, hides: Boolean(stored) };
  }

  // Only the old mark goes: an editor's, and any flag this Worker does not know, stay, and nobody becomes verified by it.
  recovered(account, character, stored, said) {
    const kept = ((stored ?? 0) | said.integrity) & ~(CHEAT | UNKNOWN);
    return kept | (this.wasVerified(account, character, stored) ? 0 : UNKNOWN);
  }

  // Inside the login's own transaction.
  store(account, character, { after, grant, hides, unsettled }, now) {
    const { runs, scores } = hides ? this.sql.get(`SELECT (SELECT COALESCE(MAX(rowid), 0) FROM unx_runs) AS runs,
      (SELECT COALESCE(MAX(recorded), 0) FROM ${this.scores}) AS scores`, account, character) : { runs: 0, scores: 0 };
    this.sql.run(`INSERT INTO unx_recoveries (account, character, granted, integrity, runs_after, scores_from, unsettled)
      VALUES (?, ?, ?, ?, ?, ?, ?)
      ON CONFLICT(account, character) DO UPDATE SET integrity = excluded.integrity, unsettled = excluded.unsettled`,
    account, character, grant ? now : 0, after, runs, hides ? Math.max(now, scores + 1) : 0, unsettled ? 1 : 0);
  }
}
