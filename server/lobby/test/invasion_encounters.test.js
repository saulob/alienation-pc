// INV-K7E392: every invasion_encounters shape a deployed database may hold reaches schema step 17 with the sides it
// knows, and no encounter of unknown side opens the Invasion (12) or Defense (13) board.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { DEFENDER_SIDE, INVADER_SIDE, UNKNOWN_SIDE, settleEncounterSides } from '../src/encounters.js';
import { Lobby } from '../src/lobby.js';
import { makeLobby } from './harness.js';

const ID = '113216523-2026-12-04T10:00:00.00Z-Player-0a0b0c';
const DAY = 24 * 3600 * 1000;

let nextIp = 60;
function signedIn(env, name) {
  const client = env.connect(`198.51.100.${nextIp++}`);
  assert.equal(client.hello({ name, build: 'CUSA00062-1.06' }).code, 'ok');
  const reply = client.call('unx.request', { req: 'login', build: 'CUSA00062-1.06',
    data: { character: { id: `${ID}-${name}`, armor: 'x', level: 10, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, integrity: 0 } });
  assert.equal(reply.code, 'ok');
  return client;
}

const score = (client, board, value) => client.call('unx.request', { req: 'score.record', board, score: value, info: '' }).result;
const refused = { recorded: false, encounter: false };
const rows = (sql) => sql.all('SELECT account, side, at FROM invasion_encounters ORDER BY account, side');
const columns = (sql) => sql.all('PRAGMA table_info(invasion_encounters)').map((c) => c.name);

function atSchema(sql, step) {
  sql.run('ALTER TABLE members DROP COLUMN admission');
  sql.run(`UPDATE meta SET v = ? WHERE k = 'schema'`, String(step));
}

function unsided(sql, entries) {
  sql.run('DROP TABLE invasion_encounters');
  sql.run('CREATE TABLE invasion_encounters (account TEXT PRIMARY KEY, at INTEGER NOT NULL)');
  for (const [account, at] of entries) sql.run('INSERT INTO invasion_encounters VALUES (?, ?)', account, at);
}

function sided(sql, entries) {
  sql.run('DELETE FROM invasion_encounters');
  for (const [account, side, at] of entries) sql.run('INSERT INTO invasion_encounters VALUES (?, ?, ?)', account, side, at);
}

// Every table but the encounters and meta, with its row count: the migration must leave them as they are.
function otherTables(sql) {
  return sql.all(`SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT IN ('invasion_encounters', 'meta')
    AND name NOT LIKE 'sqlite_%' ORDER BY name`).map(({ name }) => [name, sql.get(`SELECT COUNT(*) AS n FROM "${name}"`).n]);
}

function players(env) {
  const [ann, bob, cid, dan] = ['Ann', 'Bob', 'Cid', 'Dan'].map((name) => signedIn(env, name));
  for (const p of [ann, bob, cid, dan]) assert.equal(score(p, 2, 40).recorded, true);
  return { ann, bob, cid, dan };
}

test('schema 15 as first deployed: each row keeps its time under an unknown side and opens neither board', () => {
  const env = makeLobby();
  const { ann, bob } = players(env);
  const now = env.clock.now;
  unsided(env.host.sql, [[ann.account, now - 1000], [bob.account, now]]);
  atSchema(env.host.sql, 15);
  const before = otherTables(env.host.sql);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
  assert.deepEqual(otherTables(env.host.sql), before);
  assert.deepEqual(columns(env.host.sql), ['account', 'side', 'at']);
  assert.deepEqual(rows(env.host.sql), [{ account: ann.account, side: UNKNOWN_SIDE, at: now - 1000 },
    { account: bob.account, side: UNKNOWN_SIDE, at: now }].sort((a, b) => a.account.localeCompare(b.account)));
  for (const board of [12, 13]) assert.deepEqual(score(ann, board, 10), refused);
  assert.equal(env.host.sql.all('SELECT score FROM unx_scores WHERE board = 2').length, 4);
});

test('schema 16 as deployed: its copied pairs become unknown and every real encounter keeps its side', () => {
  const env = makeLobby();
  const { ann, bob, cid, dan } = players(env);
  const t = env.clock.now - 5000;
  sided(env.host.sql, [
    [ann.account, INVADER_SIDE, t], [ann.account, DEFENDER_SIDE, t],
    [bob.account, INVADER_SIDE, t + 1],
    [cid.account, DEFENDER_SIDE, t + 2],
    [dan.account, INVADER_SIDE, t + 3], [dan.account, DEFENDER_SIDE, t + 4],
  ]);
  atSchema(env.host.sql, 16);
  const before = otherTables(env.host.sql);
  new Lobby(env.host);
  assert.deepEqual(otherTables(env.host.sql), before);
  const by = Object.fromEntries(rows(env.host.sql).map((r) => [`${r.account}/${r.side}`, r.at]));
  assert.deepEqual(by, {
    [`${ann.account}/${UNKNOWN_SIDE}`]: t,
    [`${bob.account}/${INVADER_SIDE}`]: t + 1,
    [`${cid.account}/${DEFENDER_SIDE}`]: t + 2,
    [`${dan.account}/${INVADER_SIDE}`]: t + 3,
    [`${dan.account}/${DEFENDER_SIDE}`]: t + 4,
  });
  assert.deepEqual([score(ann, 12, 10), score(ann, 13, 10)], [refused, refused]);
  assert.deepEqual([score(bob, 12, 10).recorded, score(bob, 13, 10)], [true, refused]);
  assert.deepEqual([score(cid, 12, 10), score(cid, 13, 10).recorded], [refused, true]);
  assert.deepEqual([score(dan, 12, 10).recorded, score(dan, 13, 10).recorded], [true, true]);
});

test('schema 15 with the side-aware table and schema 14 without the table reach step 17 unchanged', () => {
  const env = makeLobby();
  const { ann } = players(env);
  const t = env.clock.now;
  sided(env.host.sql, [[ann.account, INVADER_SIDE, t]]);
  atSchema(env.host.sql, 15);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
  assert.deepEqual(rows(env.host.sql), [{ account: ann.account, side: INVADER_SIDE, at: t }]);
  assert.equal(score(ann, 12, 10).recorded, true);

  env.host.sql.run('DROP TABLE invasion_encounters');
  atSchema(env.host.sql, 14);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
  assert.deepEqual(columns(env.host.sql), ['account', 'side', 'at']);
  assert.deepEqual(rows(env.host.sql), []);
});

test('step 17 is idempotent and an unknown row never blocks a later real encounter', () => {
  const env = makeLobby();
  const { ann } = players(env);
  const t = env.clock.now - 1000;
  unsided(env.host.sql, [[ann.account, t]]);
  atSchema(env.host.sql, 15);
  new Lobby(env.host);
  const once = rows(env.host.sql);
  for (let i = 0; i < 2; i++) env.host.sql.transaction(() => settleEncounterSides(env.host.sql));
  atSchema(env.host.sql, 16);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
  assert.deepEqual(rows(env.host.sql), once);
  env.host.sql.run('INSERT INTO invasion_encounters VALUES (?, ?, ?)', ann.account, DEFENDER_SIDE, env.clock.now);
  assert.deepEqual([score(ann, 12, 10), score(ann, 13, 10).recorded], [refused, true]);
  env.advance(DAY + 1000);
  assert.deepEqual(score(ann, 13, 20), refused);
});

test('a migration step that fails leaves the database and its schema number as they were', () => {
  const env = makeLobby();
  const t = env.clock.now;
  sided(env.host.sql, [['copied', INVADER_SIDE, t], ['copied', DEFENDER_SIDE, t]]);
  atSchema(env.host.sql, 16);
  const sql = env.host.sql;
  env.host.sql = { ...sql, run: (query, ...args) => {
    if (query.includes('ON CONFLICT(account, side) DO UPDATE SET at = MAX')) throw new Error('storage interrupted');
    return sql.run(query, ...args);
  } };
  assert.throws(() => new Lobby(env.host), /storage interrupted/);
  env.host.sql = sql;
  assert.equal(sql.get(`SELECT v FROM meta WHERE k = 'schema'`).v, '16');
  assert.equal(rows(sql).length, 2);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
  assert.deepEqual(rows(sql), [{ account: 'copied', side: UNKNOWN_SIDE, at: t }]);
});
