// FIX-H8C392 and FIX-K6D831: an invader join its game cancelled or never heard answered. Until the squad's own game
// counts the invader, giving it up takes back the ranking eligibility the admission wrote, and nothing else.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Lobby } from '../src/lobby.js';
import { makeLobby } from './harness.js';

const PUBLIC = 0x04000000;
const BUILD = 'CUSA00062-1.06';
const ID = '113216523-2026-12-04T10:00:00.00Z-Player-0a0b0c';

let nextIp = 100;
function verified(env, name, identity) {
  const client = env.connect(`198.51.100.${nextIp++}`);
  if (identity) Object.assign(client, { account: identity.account, secret: identity.secret, seq: identity.seq });
  assert.equal(client.hello({ name, build: BUILD }).code, 'ok');
  assert.equal(client.call('unx.request', { req: 'login', build: BUILD,
    data: { character: { id: `${ID}-${name}`, armor: 'x', level: 10, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, integrity: 0 } }).code, 'ok');
  return client;
}

function squad(env, name = 'Host') {
  const host = verified(env, name);
  const created = host.call('room.create', { world: 1, slots: 4, flags: PUBLIC, ints: [[0x4c, 10], [0x4f, 0]],
    bin_ext: [[0x55, '0202' + '00'.repeat(0x6e)]] });
  assert.equal(created.code, 'ok');
  return { host, room: created.room.id };
}

// The join and the seq the client would name when it cancels it.
function invade(guest, room) {
  const answer = guest.call('room.join', { room, role: 'invader' });
  return { answer, seq: guest.seq };
}

const seats = (env, room) => env.host.sql.all('SELECT account, role FROM members WHERE room = ? ORDER BY member', Number(room));
const rows = (env) => env.host.sql.all('SELECT account, side, at FROM invasion_encounters ORDER BY account, side');
const board = (client, id) => client.call('unx.request', { req: 'score.record', board: id, score: 5, info: '' }).result;

test('a cancelled invader join frees the slot, closes both boards and lets the same player join cooperatively at once', () => {
  const env = makeLobby();
  const { host, room } = squad(env);
  const guest = verified(env, 'Guest');
  const { answer, seq } = invade(guest, room);
  assert.equal(answer.code, 'ok');
  assert.equal(seats(env, room).length, 2);
  assert.equal(rows(env).length, 2);
  assert.ok(JSON.stringify(guest.conn.attachment()).length < 2048, 'a socket attachment holds 2 KiB');
  host.events('room.member_joined');

  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(seats(env, room).map((s) => s.account), [host.account]);
  assert.deepEqual(rows(env), []);
  assert.deepEqual(board(guest, 12), { recorded: false, encounter: false });
  assert.deepEqual(board(host, 13), { recorded: false, encounter: false });
  assert.deepEqual(host.events('room.member_left').map((e) => e.why), ['leave']);

  assert.equal(guest.call('room.join', { room }).code, 'ok');
  assert.deepEqual(seats(env, room).map((s) => s.role), ['', '']);
  assert.deepEqual(rows(env), []);
  // The slot is open to another invader.
  assert.equal(invade(verified(env, 'Other'), room).answer.code, 'ok');
});

test('cancelling restores the eligibility an earlier invasion had earned, at its own time', () => {
  const env = makeLobby();
  const { host, room } = squad(env);
  const guest = verified(env, 'Guest');
  assert.equal(invade(guest, room).answer.code, 'ok');
  assert.equal(guest.call('room.leave', { room }).code, 'ok');
  const earned = rows(env);
  assert.equal(earned.length, 2);
  env.advance(3600 * 1000);

  const again = invade(guest, room);
  assert.equal(again.answer.code, 'ok');
  assert.notDeepEqual(rows(env), earned);
  assert.equal(guest.call('room.leave', { room, cancel: again.seq }).code, 'ok');
  assert.deepEqual(rows(env), earned);
  assert.equal(seats(env, room).length, 1);
  assert.equal(host.account, seats(env, room)[0].account);
});

test('a player seated beside the cancelled invader keeps no Defense eligibility from it', () => {
  const env = makeLobby();
  const { room } = squad(env);
  const guest = verified(env, 'Guest');
  const mate = verified(env, 'Mate');
  const { seq } = invade(guest, room);
  env.advance(50);
  assert.equal(mate.call('room.join', { room }).code, 'ok');
  assert.equal(rows(env).filter((r) => r.account === mate.account).length, 1);
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(rows(env), []);
  assert.equal(seats(env, room).length, 2);
});

test('a stale or foreign cancel takes no seat and no eligibility', () => {
  const env = makeLobby();
  const { room } = squad(env);
  const guest = verified(env, 'Guest');
  const first = invade(guest, room);
  assert.equal(guest.call('room.leave', { room, cancel: first.seq }).code, 'ok');
  const second = invade(guest, room);
  assert.equal(second.answer.code, 'ok');
  const kept = rows(env);
  // Late: names the join before. Out of order: names a join this one refused as a second seat.
  assert.equal(guest.call('room.leave', { room, cancel: first.seq }).code, 'ok');
  const refused = invade(guest, room);
  assert.equal(refused.answer.code, 'in_room');
  assert.equal(guest.call('room.leave', { room, cancel: refused.seq }).code, 'ok');
  assert.equal(seats(env, room).length, 2);
  assert.deepEqual(rows(env), kept);
  // A refused join leaves nothing a cancel could act on.
  const late = verified(env, 'Late');
  const full = invade(late, room);
  assert.equal(full.answer.code, 'invader_present');
  assert.equal(late.call('room.leave', { room, cancel: full.seq }).code, 'ok');
  assert.equal(seats(env, room).length, 2);
  assert.deepEqual(rows(env), kept);
});

test('long after the admission a cancel only leaves: a played invasion keeps its eligibility', () => {
  const env = makeLobby();
  const { room } = squad(env);
  const guest = verified(env, 'Guest');
  const { seq } = invade(guest, room);
  const earned = rows(env);
  env.advance(20001);
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.equal(seats(env, room).length, 1);
  assert.deepEqual(rows(env), earned);
});

test('a socket out of room operations can still leave the seat it holds', () => {
  const env = makeLobby();
  const { room } = squad(env);
  const guest = verified(env, 'Guest');
  assert.equal(guest.call('room.join', { room }).code, 'ok');
  let refused;
  for (let i = 0; i < 40 && !refused; i++) {
    const answer = guest.call('room.search', { world: 1 });
    if (answer.code === 'limit') refused = answer;
  }
  assert.ok(refused, 'the room bucket did not empty');
  // A leave of a room it holds no seat in is still counted.
  assert.equal(guest.call('room.leave', { room: '999999' }).code, 'limit');
  assert.equal(guest.call('room.leave', { room }).code, 'ok');
  assert.equal(seats(env, room).length, 1);
});

// The host's description as its game publishes it: invasion allowed, with this many invaders.
const announce = (owner, room, invaders = 1) => owner.call('room.set_external', { room,
  bin_ext: [[0x55, `02${(2 | (invaders << 2)).toString(16).padStart(2, '0')}${'00'.repeat(0x6e)}`]] });
const scores = (env) => env.host.sql.all('SELECT board, account, score FROM unx_scores ORDER BY board, account');
const accounts = (env, room) => seats(env, room).map((s) => s.account);

function admitted(env) {
  const { host, room } = squad(env);
  const guest = verified(env, 'Guest');
  const { answer, seq } = invade(guest, room);
  assert.equal(answer.code, 'ok');
  assert.equal(rows(env).length, 2);
  host.events('room.member_joined');
  return { host, guest, room, seq, member: answer.me };
}

test('once the squad announced the invader, its cancel only leaves: nobody loses eligibility', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const earned = rows(env);
  assert.equal(announce(host, room).code, 'ok');
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(accounts(env, room), [host.account]);
  assert.deepEqual(rows(env), earned);
  assert.equal(board(host, 13).recorded, true);
});

test('a cancel after a defender victory keeps the stored score and the eligibility', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const earned = rows(env);
  assert.equal(announce(host, room).code, 'ok');
  assert.equal(board(host, 13).recorded, true);
  assert.equal(announce(host, room, 0).code, 'ok');
  const stored = scores(env);
  assert.equal(stored.length, 1);
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(scores(env), stored);
  assert.deepEqual(rows(env), earned);
});

test('a player seated beside an announced invader keeps its Defense eligibility', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const mate = verified(env, 'Mate');
  assert.equal(mate.call('room.join', { room }).code, 'ok');
  const earned = rows(env);
  assert.equal(earned.length, 3);
  assert.equal(announce(host, room).code, 'ok');
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(rows(env), earned);
});

test('only an invader count from the squad itself announces an invader', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  assert.equal(announce(host, room, 0).code, 'ok');
  assert.equal(host.call('room.set_external', { room, ints: [[0x4c, 11]] }).code, 'ok');
  assert.equal(host.call('room.set_external', { room, bin_ext: [[0x55, '0206']] }).code, 'ok');
  assert.equal(announce(guest, room).code, 'not_owner');
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(rows(env), []);
});

test('an invader that inherited the room cannot announce itself', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  assert.equal(host.call('room.leave', { room }).code, 'ok');
  assert.equal(announce(guest, room).code, 'ok');
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(rows(env), []);
});

test('an announcement the write budget refuses still counts', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const earned = rows(env);
  let refused = false;
  for (let i = 0; i < 500 && !refused; i++) {
    refused = host.call('room.set_external', { room, ints: [[0x4c, 20 + i]] }).code === 'limit';
    env.clock.now += 20;
  }
  assert.ok(refused, 'the write budget did not empty');
  assert.equal(announce(host, room).code, 'limit');
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.deepEqual(rows(env), earned);
});

test('a connection lost on an unanswered invader join leaves no seat and no eligibility after the grace', () => {
  const env = makeLobby();
  const { host, guest, room } = admitted(env);
  env.advance(1000);
  guest.drop();
  env.advance(29000);
  assert.equal(seats(env, room).length, 2, 'the grace is the usual one');
  env.advance(1001);
  assert.deepEqual(accounts(env, room), [host.account]);
  assert.deepEqual(rows(env), []);
  assert.deepEqual(host.events('room.member_left').map((e) => e.why), ['disconnect']);
  assert.equal(invade(verified(env, 'Other'), room).answer.code, 'ok');
});

test('the reconnected client releases the join it never heard answered, once, and only that one', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  guest.drop();
  const back = verified(env, 'Guest', guest);
  const stranger = verified(env, 'Stranger');
  // Another account and another request number release nothing.
  assert.equal(stranger.call('room.leave', { room, abandoned: seq }).code, 'ok');
  assert.equal(back.call('room.leave', { room, abandoned: seq + 100 }).code, 'ok');
  assert.equal(back.call('room.leave', { room, abandoned: String(seq) }).code, 'ok');
  assert.equal(seats(env, room).length, 2);
  assert.equal(back.call('room.leave', { room, abandoned: seq }).code, 'ok');
  assert.deepEqual(accounts(env, room), [host.account]);
  assert.deepEqual(rows(env), []);
  assert.deepEqual(host.events('room.member_left').map((e) => e.why), ['disconnect']);
  const again = invade(back, room);
  assert.equal(again.answer.code, 'ok');
  const kept = rows(env);
  assert.equal(back.call('room.leave', { room, abandoned: seq }).code, 'ok', 'a duplicate');
  assert.equal(back.call('room.leave', { room, abandoned: again.seq }).code, 'ok', 'the seat this socket holds');
  assert.equal(seats(env, room).length, 2);
  assert.deepEqual(rows(env), kept);
});

test('a release also takes the seat of an old socket the lobby still thinks open', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const back = verified(env, 'Guest', guest);
  assert.equal(back.call('room.leave', { room, abandoned: seq }).code, 'ok');
  assert.deepEqual(accounts(env, room), [host.account]);
  assert.deepEqual(rows(env), []);
  assert.equal(guest.closedWith?.code, 4001);
});

test('a release of an announced invasion frees the seat and keeps the eligibility', () => {
  const env = makeLobby();
  const { host, guest, room, seq } = admitted(env);
  const earned = rows(env);
  assert.equal(announce(host, room).code, 'ok');
  guest.drop();
  const back = verified(env, 'Guest', guest);
  assert.equal(back.call('room.leave', { room, abandoned: seq }).code, 'ok');
  assert.equal(seats(env, room).length, 1);
  assert.deepEqual(rows(env), earned);
});

test('an invader keeps the reconnect grace: resume, and eligibility once announced', () => {
  for (const announced of [true, false]) {
    const env = makeLobby();
    const { host, guest, room, member } = admitted(env);
    const earned = rows(env);
    if (announced) assert.equal(announce(host, room).code, 'ok');
    guest.drop();
    env.advance(20000);
    const back = verified(env, 'Guest', guest);
    assert.equal(back.call('room.resume', { room, member }).code, 'ok');
    env.advance(30001);
    assert.equal(seats(env, room).length, 2);
    assert.deepEqual(rows(env), earned);
    if (!announced) continue;
    back.drop();
    env.advance(30001);
    assert.equal(seats(env, room).length, 1);
    assert.deepEqual(rows(env), earned);
  }
});

test('an unannounced connection lost long after the admission keeps its eligibility', () => {
  const env = makeLobby();
  const { guest, room } = admitted(env);
  const earned = rows(env);
  env.advance(20001);
  guest.drop();
  env.advance(30001);
  assert.equal(seats(env, room).length, 1);
  assert.deepEqual(rows(env), earned);
});

test('the admission record survives a restart of the lobby', () => {
  const env = makeLobby();
  const { guest, room } = admitted(env);
  guest.drop();
  const restarted = new Lobby(env.host);
  env.clock.now += 30001;
  restarted.alarm();
  assert.equal(seats(env, room).length, 1);
  assert.deepEqual(rows(env), []);
});

test('released clients: a plain leave, a kick and cooperative play take nothing back', () => {
  for (const ends of ['leave', 'kick']) {
    const env = makeLobby();
    const { host, guest, room, member } = admitted(env);
    const earned = rows(env);
    const answer = ends === 'leave' ? guest.call('room.leave', { room }) : host.call('room.kick', { room, member });
    assert.equal(answer.code, 'ok');
    assert.equal(seats(env, room).length, 1);
    assert.deepEqual(rows(env), earned);
  }
  const env = makeLobby();
  const { room } = squad(env);
  const mate = verified(env, 'Mate');
  const joined = mate.call('room.join', { room });
  assert.equal(joined.code, 'ok');
  assert.ok(joined.room.members.every((m) => !('admission' in m)));
  for (const { admission } of env.host.sql.all('SELECT admission FROM members')) assert.deepEqual(Object.keys(JSON.parse(admission)), ['login']);
  mate.drop();
  const back = verified(env, 'Mate', mate);
  assert.equal(back.call('room.resume', { room, member: joined.me }).code, 'ok');
  assert.deepEqual(rows(env), []);
});

test('a schema 18 database gains the admission column without touching its seats', () => {
  const env = makeLobby();
  const { guest, room, seq } = admitted(env);
  env.host.sql.run('ALTER TABLE members DROP COLUMN admission');
  env.lobby.setMeta('schema', 18);
  const earned = rows(env);
  assert.equal(new Lobby(env.host).meta('schema'), '20');
  assert.equal(seats(env, room).length, 2);
  assert.deepEqual(rows(env), earned);
  // A seat admitted before has no record: a cancel of it changes nothing.
  assert.equal(guest.call('room.leave', { room, cancel: seq }).code, 'ok');
  assert.equal(seats(env, room).length, 2);
});
