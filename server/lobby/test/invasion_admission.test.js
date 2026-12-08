// INV-H8D462: the invader admission as the third real attempt ran it (CUSA00062-1.06, verified characters, public squad
// with invasion allowed, session first, then room.join as the invader), on the database the deployed Worker had.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Lobby } from '../src/lobby.js';
import { makeLobby } from './harness.js';

const PUBLIC = 0x04000000;
const HIDDEN = 0x14000000;
const ID = '113216523-2026-12-04T10:00:00.00Z-Player-0a0b0c';
const BUILD = 'CUSA00062-1.06';

function description() {
  return [0x55, '0202' + '00'.repeat(0x6e)];
}

function sessionData(room) {
  const bytes = Buffer.alloc(16);
  bytes.writeBigUInt64LE(BigInt(room), 0);
  bytes.writeUInt32LE(1, 8);
  bytes.writeUInt16LE(1, 12);
  bytes[14] = 4;
  bytes[15] = 0xcc;
  return bytes.toString('hex');
}

let nextIp = 40;
function verified(env, name) {
  const client = env.connect(`198.51.100.${nextIp++}`);
  assert.equal(client.hello({ name, build: BUILD }).code, 'ok');
  const login = client.call('unx.request', { req: 'login', build: BUILD,
    data: { character: { id: `${ID}-${name}`, armor: 'x', level: 10, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, integrity: 0 } });
  assert.equal(login.code, 'ok');
  return client;
}

// The host's game: a hidden room, its session, then public (Hosting Preferences: Public, invasion allowed).
function squad(env) {
  const host = verified(env, 'SauloA');
  const created = host.call('room.create', { world: 1, slots: 4, flags: HIDDEN, ints: [[0x4c, 10], [0x4f, 0], [0x4e, 0], [0x4d, 0]],
    bin_ext: [description()] });
  assert.equal(created.code, 'ok');
  const room = created.room.id;
  const session = host.call('session.create', { private: false, max: 4, data: sessionData(room) });
  assert.equal(session.code, 'ok');
  assert.equal(host.call('room.set_internal', { room, flag_mask: HIDDEN, flag_value: PUBLIC }).code, 'ok');
  assert.equal(host.call('udp', { port: 57200 }).code, 'ok');
  return { host, room, session: session.session };
}

// The guest's game: the early native session join, the session's room, then the invader join.
function invade(guest, session) {
  assert.equal(guest.call('udp', { port: 57201 }).code, 'ok');
  assert.equal(guest.call('session.join', { session }).code, 'ok');
  const data = guest.call('session.data', { session });
  assert.equal(data.code, 'ok');
  const room = BigInt.asUintN(64, Buffer.from(data.data, 'hex').readBigUInt64LE(0)).toString();
  return guest.call('room.join', { room, role: 'invader' });
}

// Schema step 15 as it was first deployed: the encounter table without sides.
function unsidedEncounters(sql) {
  sql.run('DROP TABLE invasion_encounters');
  sql.run('CREATE TABLE invasion_encounters (account TEXT PRIMARY KEY, at INTEGER NOT NULL)');
  sql.run('ALTER TABLE members DROP COLUMN admission');
  sql.run(`UPDATE meta SET v = '15' WHERE k = 'schema'`);
}

const seats = (env, room) => env.host.sql.all('SELECT member, account, role FROM members WHERE room = ? ORDER BY member', Number(room));
const encounters = (env) => env.host.sql.all('SELECT account, side FROM invasion_encounters ORDER BY account, side');

function assertNothingAdmitted(env, host, guest, room) {
  assert.deepEqual(seats(env, room).map((s) => s.member), [0x10]);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM invasion_encounters').n, 0);
  assert.deepEqual(host.events('room.member_joined'), []);
  assert.deepEqual(host.events('peer'), []);
  // The guest's next endpoint report reaches no one: it holds no seat.
  assert.equal(guest.call('udp', { port: 56983 }).code, 'ok');
  assert.deepEqual(host.events('peer'), []);
  const [listed] = verified(env, `Reader${nextIp}`).call('rooms.list').rooms;
  assert.deepEqual([listed.invasion, listed.invadable, listed.players], ['allowed', true, 1]);
}

test('the deployed database: the invader join failed at the encounter write and now leaves no seat behind', () => {
  const logs = [];
  const env = makeLobby({ log: (text) => logs.push(text) });
  unsidedEncounters(env.host.sql);
  const { host, room, session } = squad(env);
  const guest = verified(env, 'SauloB');
  assert.equal(invade(guest, session).code, 'internal');
  assertNothingAdmitted(env, host, guest, room);
  assert.match(logs.join('\n'), /internal error in room\.join \d+: stage admission, schema 15\/19, nothing stored: Error: .*invasion_encounters has no column named side/);
  assert.doesNotMatch(logs.join('\n'), /SauloB|198\.51\.100|secret/);
});

test('the Worker restarted on that database repairs the table and the same sequence seats the invader once', () => {
  const env = makeLobby({ log: (text) => { throw new Error(text); } });
  env.host.sql.run('DROP TABLE invasion_encounters');
  env.host.sql.run('CREATE TABLE invasion_encounters (account TEXT PRIMARY KEY, at INTEGER NOT NULL)');
  env.host.sql.run(`INSERT INTO invasion_encounters VALUES ('old', ?)`, env.clock.now);
  env.host.sql.run('ALTER TABLE members DROP COLUMN admission');
  env.host.sql.run(`UPDATE meta SET v = '15' WHERE k = 'schema'`);
  const lobby = new Lobby(env.host);
  assert.equal(lobby.meta('schema'), '19');
  assert.deepEqual(encounters(env), [{ account: 'old', side: 'unknown' }]);
  env.lobby = lobby;
  const restarted = { ...env, connect: (ip) => Object.assign(env.connect(ip), { lobby }) };
  const { host, room, session } = squad(restarted);
  const guest = verified(restarted, 'SauloB');
  const joined = invade(guest, session);
  assert.equal(joined.code, 'ok');
  assert.equal(joined.me, 0x20);
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', 'invader']);
  assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), ['invader']);
  assert.equal(host.events('peer').length, 1);
  assert.deepEqual(encounters(env).filter((e) => e.account !== 'old').map((e) => e.side).sort(), ['defender', 'invader']);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
});

test('a failure after the seat was written rolls the whole admission back; a retry then succeeds', () => {
  const logs = [];
  const env = makeLobby({ log: (text) => logs.push(text) });
  const { host, room, session } = squad(env);
  const mate = verified(env, 'Mate');
  assert.equal(mate.call('room.join', { room }).code, 'ok');
  host.events('room.member_joined');
  host.events('peer');
  const sql = env.host.sql;
  let armed = true;
  env.host.sql = { ...sql, run: (query, ...args) => {
    if (armed && query.startsWith('UPDATE rooms SET platforms')) {
      armed = false;
      throw new Error('storage interrupted');
    }
    return sql.run(query, ...args);
  } };
  const guest = verified(env, 'SauloB');
  const peak = sql.get('SELECT peak_members FROM rooms WHERE id = ?', Number(room)).peak_members;
  assert.equal(invade(guest, session).code, 'internal');
  assert.deepEqual(seats(env, room).map((s) => s.member), [0x10, 0x20]);
  assert.deepEqual(encounters(env), []);
  assert.equal(sql.get('SELECT peak_members FROM rooms WHERE id = ?', Number(room)).peak_members, peak);
  assert.deepEqual(host.events('room.member_joined'), []);
  assert.deepEqual(mate.events('room.member_joined'), []);
  assert.match(logs.join('\n'), /stage admission, schema 19\/19, nothing stored: Error: storage interrupted/);
  const again = guest.call('room.join', { room, role: 'invader' });
  assert.equal(again.code, 'ok');
  assert.equal(host.events('room.member_joined').length, 1);
  assert.equal(encounters(env).length, 3);
});

test('the same join repeated on the seated socket is refused as in_room and changes nothing', () => {
  const env = makeLobby({ log: (text) => { throw new Error(text); } });
  const { host, room, session } = squad(env);
  const guest = verified(env, 'SauloB');
  const first = invade(guest, session);
  assert.equal(first.code, 'ok');
  // The game's own late re-join of its room must fail, or Matching2 would drop the seat it holds (ALN-YB9NZA).
  assert.equal(guest.call('room.join', { room, role: 'invader' }).code, 'in_room');
  assert.equal(guest.call('room.join', { room }).code, 'in_room');
  assert.equal(host.events('room.member_joined').length, 1);
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', 'invader']);
  assert.equal(encounters(env).length, 2);
});

test('a reconnect resumes the seat; a fresh join meanwhile neither takes nor deletes it', () => {
  const env = makeLobby({ log: (text) => { throw new Error(text); } });
  const { room, session } = squad(env);
  const guest = verified(env, 'SauloB');
  const { me } = invade(guest, session);
  guest.drop();
  const back = env.connect('198.51.100.200');
  Object.assign(back, { account: guest.account, secret: guest.secret });
  assert.equal(back.hello({ name: 'SauloB', build: BUILD }).code, 'ok');
  assert.equal(back.call('room.join', { room, role: 'invader' }).code, 'invader_present');
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', 'invader']);
  assert.equal(back.call('room.resume', { room, member: me }).code, 'ok');
  assert.equal(encounters(env).length, 2);
});

test('a failing event after the answer is logged, the seat stays and the joiner gets one answer', () => {
  const logs = [];
  const env = makeLobby({ log: (text) => logs.push(text) });
  const { host, room, session } = squad(env);
  host.drop();
  const sql = env.host.sql;
  env.host.sql = { ...sql, run: (query, ...args) => {
    if (query.startsWith('UPDATE members SET held')) throw new Error('storage interrupted');
    return sql.run(query, ...args);
  } };
  const guest = verified(env, 'SauloB');
  const before = guest.inbox.length;
  assert.equal(invade(guest, session).code, 'ok');
  assert.equal(guest.inbox.slice(before).filter((m) => 're' in m).length, 0);
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', 'invader']);
  assert.match(logs.join('\n'), /internal error in room\.join -: stage admission events, schema 19\/19, stored before the failure/);
});

test('a cooperative join of the same squad is unchanged and records no encounter', () => {
  const env = makeLobby({ log: (text) => { throw new Error(text); } });
  const { host, room } = squad(env);
  const mate = verified(env, 'Mate');
  const joined = mate.call('room.join', { room });
  assert.equal(joined.code, 'ok');
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', '']);
  assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), [undefined]);
  assert.deepEqual(encounters(env), []);
});

for (const side of ['invader', 'defender']) {
  test(`a failure writing the ${side} encounter rolls the admission back; the host never sees a peer`, () => {
    const logs = [];
    const env = makeLobby({ log: (text) => logs.push(text) });
    const { host, room, session } = squad(env);
    const sql = env.host.sql;
    let armed = true;
    env.host.sql = { ...sql, run: (query, ...args) => {
      if (armed && query.trimStart().startsWith('INSERT INTO invasion_encounters') && args[1] === side) {
        armed = false;
        throw new Error('storage interrupted');
      }
      return sql.run(query, ...args);
    } };
    const guest = verified(env, 'SauloB');
    assert.equal(invade(guest, session).code, 'internal');
    assertNothingAdmitted(env, host, guest, room);
    assert.match(logs.join('\n'), /stage admission, schema 19\/19, nothing stored: Error: storage interrupted/);
    assert.equal(guest.call('room.join', { room, role: 'invader' }).code, 'ok');
    assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), ['invader']);
    assert.equal(host.events('peer').length, 1);
    assert.deepEqual(encounters(env).map((e) => e.side).sort(), ['defender', 'invader']);
  });
}

test('a failed Invade leaves nothing to become cooperative; an explicit Join afterwards is an ordinary join', () => {
  const env = makeLobby({ log: () => {} });
  const { host, room, session } = squad(env);
  const sql = env.host.sql;
  env.host.sql = { ...sql, run: (query, ...args) => {
    if (query.trimStart().startsWith('INSERT INTO invasion_encounters')) throw new Error('storage interrupted');
    return sql.run(query, ...args);
  } };
  const guest = verified(env, 'SauloB');
  assert.equal(invade(guest, session).code, 'internal');
  env.host.sql = sql;
  assertNothingAdmitted(env, host, guest, room);
  const joined = guest.call('room.join', { room });
  assert.equal(joined.code, 'ok');
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', '']);
  assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), [undefined]);
  assert.deepEqual(encounters(env), []);
});
