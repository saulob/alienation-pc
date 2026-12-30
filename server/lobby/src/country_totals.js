// The country statistics from sums per country and character, so that a report reads what changed and not every mission
// ever played. The sums are in unx_country_players, which every Worker creates and none uses any more: its `account` holds
// "<account>/<character>". Missions are only ever added, so the ones after the last rowid summed are new, whichever Worker
// stored them. "/<account>/<character>" holds the ones a recovery left hidden (recovery.js): stored, but nobody's.
import { RECOVERIES } from './recovery.js';

const MARK = 'country_runs';
const BATCH = 100_000; // the grouping of one step stays in memory

const MOST = Number.MAX_SAFE_INTEGER;
// Never an integer overflow nor a number JavaScript cannot hold: a sum stops at the largest exact one.
export const sum = (column) => `CAST(MIN(TOTAL(${column}), ${MOST}) AS INTEGER)`;

const HERO = `IIF(unx_runs.rowid <= (SELECT x.runs_after FROM unx_recoveries x WHERE x.account = unx_runs.account AND x.character = unx_runs.character), '/', '')
  || unx_runs.account || '/' || unx_runs.character`;
const SUMS = `FROM unx_country_players t
  CROSS JOIN unx_characters c ON c.account = substr(t.account, 1, instr(t.account, '/') - 1)
    AND c.character = substr(t.account, instr(t.account, '/') + 1)
  CROSS JOIN unx_players p ON p.account = c.account
  ${RECOVERIES}`;

export class CountryTotals {
  // counted: SQL for "the character `c` of the player `p` takes part"
  constructor(sql, counted) {
    this.sql = sql;
    this.counted = counted;
    this.changed();
  }

  // Somebody who has missions began or ceased to take part.
  changed() {
    this.shown = null;
    this.stale = new Set();
  }

  // What was summed of a character so far, once all of it is, stays hidden. Inside the login's own transaction.
  hide(account, character) {
    this.sql.run(`UPDATE OR REPLACE unx_country_players SET account = '/' || account WHERE account = ?1 || '/' || ?2
      AND country IN (SELECT DISTINCT country FROM unx_runs WHERE account = ?1 AND character = ?2)`, account, character);
  }

  // Each step keeps what it summed together with how far it came, so a failure loses and repeats nothing.
  catchUp() {
    const { newest, mark } = this.sql.get(`SELECT (SELECT COALESCE(MAX(rowid), 0) FROM unx_runs) AS newest,
      (SELECT CAST(v AS INTEGER) FROM meta WHERE k = ?) AS mark`, MARK);
    if (mark === newest) return;
    if (!newest && mark === null && !this.sql.get('SELECT 1 AS row FROM unx_country_players LIMIT 1')) return;
    let done = mark !== null && mark < newest ? mark : 0;
    if (!done) this.changed();
    if (this.shown) {
      for (const { country } of this.sql.all('SELECT DISTINCT country FROM unx_runs NOT INDEXED WHERE rowid > ?', done)) this.stale.add(country);
    }
    do {
      const from = done;
      const to = Math.min(newest, from + BATCH);
      this.sql.transaction(() => {
        if (!from) this.sql.run('DELETE FROM unx_country_players');
        this.sql.run(`INSERT INTO unx_country_players (country, account, score, kills, missions)
          SELECT country, ${HERO} AS hero, ${sum('score')}, ${sum('kills')}, COUNT(*) FROM unx_runs NOT INDEXED
          WHERE rowid > ? AND rowid <= ? GROUP BY country, hero
          ON CONFLICT(country, account) DO UPDATE SET score = MIN(score + excluded.score, ${MOST}),
            kills = MIN(kills + excluded.kills, ${MOST}), missions = missions + excluded.missions`, from, to);
        this.sql.run('INSERT INTO meta (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v', MARK, String(to));
      });
      done = to;
    } while (done < newest);
  }

  read(where, ...args) {
    return this.sql.all(`SELECT t.country, ${sum('t.score')} AS score, ${sum('t.kills')} AS kills, COUNT(DISTINCT c.account) AS players
      ${SUMS} WHERE t.country != '' AND ${where} AND ${this.counted} GROUP BY t.country ORDER BY t.country`, ...args);
  }

  // {country, score, kills, players} of every country with a counted mission, by code. Shared by everyone who asks.
  rows() {
    this.catchUp();
    if (!this.shown) {
      this.shown = this.read('1');
      this.stale.clear();
    } else if (this.stale.size) {
      const fresh = this.read('t.country IN (SELECT value FROM json_each(?))', JSON.stringify([...this.stale]));
      this.shown = [...this.shown.filter((row) => !this.stale.has(row.country)), ...fresh].sort((a, b) => (a.country < b.country ? -1 : 1));
      this.stale.clear();
    }
    return this.shown;
  }

  // Missions stored, and those of characters that take part, with or without a country.
  missions() {
    this.catchUp();
    return {
      stored: this.sql.get('SELECT CAST(TOTAL(missions) AS INTEGER) AS n FROM unx_country_players').n,
      counted: this.sql.get(`SELECT CAST(TOTAL(t.missions) AS INTEGER) AS n ${SUMS} WHERE ${this.counted}`).n,
    };
  }
}
