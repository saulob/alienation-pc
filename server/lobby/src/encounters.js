// Who took part in an invasion lately, and on which side (docs/ONLINE.md, Invasion); kept apart from invasion.js so the
// score boards can ask. The invader may record the Invasion board and a defender the Defense board, for a day.
export const ENCOUNTER_MS = 24 * 3600 * 1000;
export const INVADER_SIDE = 'invader';
export const DEFENDER_SIDE = 'defender';
export const INVASION_ENCOUNTER_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS invasion_encounters (account TEXT NOT NULL, side TEXT NOT NULL, at INTEGER NOT NULL,
     PRIMARY KEY (account, side))`,
];

// Schema step 15 was first deployed as (account PRIMARY KEY, at) without sides, and CREATE TABLE IF NOT EXISTS keeps
// that table, so every encounter write failed. Deployed as is; step 17 (settleEncounterSides) corrects its copies.
export function repairEncounters(sql) {
  const columns = sql.all('PRAGMA table_info(invasion_encounters)').map((c) => c.name);
  if (columns.includes('side')) return;
  if (columns.length) sql.run('ALTER TABLE invasion_encounters RENAME TO invasion_encounters_unsided');
  for (const statement of INVASION_ENCOUNTER_MIGRATION) sql.run(statement);
  if (!columns.length) return;
  for (const side of [INVADER_SIDE, DEFENDER_SIDE]) {
    sql.run('INSERT INTO invasion_encounters (account, side, at) SELECT account, ?, at FROM invasion_encounters_unsided', side);
  }
  sql.run('DROP TABLE invasion_encounters_unsided');
}

// Kept for its time only: no board accepts it.
export const UNKNOWN_SIDE = 'unknown';

// Step 16 gave every row of the unsided table both sides at the row's own time, which let one old encounter open both
// boards. One admission never seats an account on both sides at one instant, so such a pair is a copy: it goes back to
// an unknown side, like any unsided table still left.
export function settleEncounterSides(sql) {
  const columns = sql.all('PRAGMA table_info(invasion_encounters)').map((c) => c.name);
  if (columns.length && !columns.includes('side')) sql.run('ALTER TABLE invasion_encounters RENAME TO invasion_encounters_unsided');
  for (const statement of INVASION_ENCOUNTER_MIGRATION) sql.run(statement);
  if (columns.length && !columns.includes('side')) {
    sql.run('INSERT INTO invasion_encounters (account, side, at) SELECT account, ?, at FROM invasion_encounters_unsided', UNKNOWN_SIDE);
    sql.run('DROP TABLE invasion_encounters_unsided');
    return;
  }
  const copies = sql.all(`SELECT i.account, i.at FROM invasion_encounters i JOIN invasion_encounters d
    ON d.account = i.account AND d.side = ? AND d.at = i.at WHERE i.side = ?`, DEFENDER_SIDE, INVADER_SIDE);
  for (const { account, at } of copies) {
    sql.run('DELETE FROM invasion_encounters WHERE account = ? AND side IN (?, ?)', account, INVADER_SIDE, DEFENDER_SIDE);
    sql.run(`INSERT INTO invasion_encounters (account, side, at) VALUES (?, ?, ?)
      ON CONFLICT(account, side) DO UPDATE SET at = MAX(at, excluded.at)`, account, UNKNOWN_SIDE, at);
  }
}

const BOARD_SIDE = { 12: INVADER_SIDE, 13: DEFENDER_SIDE };

// Returns each row's earlier time (0: none), what revokeEncounters needs to take this write back.
export function recordEncounter(sql, now, side, accounts) {
  return [...new Set(accounts)].map((account) => {
    const earlier = sql.all('SELECT * FROM invasion_encounters WHERE account = ?', account).find((r) => r.side === side)?.at ?? 0;
    sql.run(`INSERT INTO invasion_encounters (account, side, at) VALUES (?, ?, ?)
      ON CONFLICT(account, side) DO UPDATE SET at = excluded.at`, account, side, now);
    return [account, side, earlier];
  });
}

// A row a later admission wrote again is left to it.
export function revokeEncounters(sql, at, written) {
  for (const [account, side, earlier] of written) {
    if (earlier) sql.run('UPDATE invasion_encounters SET at = ? WHERE account = ? AND side = ? AND at = ?', earlier, account, side, at);
    else sql.run('DELETE FROM invasion_encounters WHERE account = ? AND side = ? AND at = ?', account, side, at);
  }
}

// Whether `account` took part in an invasion on the side the board belongs to; boards that are not an invasion's are free.
export function encounterAllows(sql, now, account, board) {
  const side = BOARD_SIDE[board];
  if (!side) return true;
  const row = sql.get('SELECT at FROM invasion_encounters WHERE account = ? AND side = ?', account, side);
  return !!row && now >= row.at && now - row.at <= ENCOUNTER_MS;
}
