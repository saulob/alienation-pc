// ALN-8SBSF3: the room's world field is the character's World Level, not a fixed matching world. World Level 1 is 0,
// World Level 2 is 1; older launchers published 1 and still carried the level in searchable attribute 0x4f.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { ROOM, makeLobby } from './harness.js';

const WORLD_LEVEL = 0x4f;

function greeted(env, name) {
  const client = env.connect();
  assert.equal(client.hello({ name }).code, 'ok');
  return client;
}

function roomOn(env, { name = 'Alpha', world = 0, level = 0, slots = 4, ints = [] } = {}) {
  const host = greeted(env, name);
  const created = host.call('room.create', {
    ...ROOM,
    world,
    slots,
    ints: [[0x4c, 10], [WORLD_LEVEL, level], [0x4e, 5], [0x4d, 0], ...ints],
  });
  assert.equal(created.code, 'ok');
  return { host, room: created.room };
}

function find(client, world, level) {
  const reply = client.call('room.search', { world, filters: [[WORLD_LEVEL, 1, level]] });
  assert.equal(reply.code, 'ok');
  return reply;
}

function worldLevelIn(ints) {
  return new Map(ints).get(WORLD_LEVEL);
}

test('World Level 1 is room world 0 and is found only by World Level 1', () => {
  const env = makeLobby({ log: () => {} });
  const one = roomOn(env, { world: 0, level: 0 });
  const two = roomOn(env, { name: 'Bravo', world: 1, level: 1 });
  assert.equal(one.room.world, 0);
  assert.equal(two.room.world, 1);

  const guest = greeted(env, 'Guest');
  const atOne = find(guest, 0, 0);
  assert.deepEqual(atOne.rooms.map((r) => r.id), [String(one.room.id)]);
  assert.equal(worldLevelIn(atOne.rooms[0].ints), 0);
  const atTwo = find(guest, 0, 1);
  assert.deepEqual(atTwo.rooms.map((r) => r.id), [String(two.room.id)]);
  assert.equal(worldLevelIn(atTwo.rooms[0].ints), 1);

  const external = guest.call('room.external', { rooms: [String(one.room.id)] });
  assert.equal(external.code, 'ok');
  assert.equal(external.rooms[0].world, 0);
  assert.equal(worldLevelIn(external.rooms[0].ints), 0);
});

test('a World Level 2 room is not offered to a World Level 1 search', () => {
  const env = makeLobby({ log: () => {} });
  roomOn(env, { name: 'Progressed', world: 1, level: 1 });
  const guest = greeted(env, 'Guest');
  assert.equal(find(guest, 0, 0).total, 0);
  assert.equal(find(guest, 0, 1).total, 1);
});

test('an older launcher room is corrected from attribute 0x4f and follows later level changes', () => {
  const env = makeLobby({ log: () => {} });
  const { host, room } = roomOn(env, { world: 1, level: 0 });
  assert.equal(room.world, 0);
  assert.equal(env.lobby.roomRow(room.id).world, 0);

  const nowTwo = host.call('room.set_external', { room: room.id, ints: [[WORLD_LEVEL, 1]] });
  assert.equal(nowTwo.code, 'ok');
  assert.equal(env.lobby.roomRow(room.id).world, 1);
  const external = host.call('room.external', { rooms: [String(room.id)] });
  assert.equal(external.rooms[0].world, 1);
  assert.equal(worldLevelIn(external.rooms[0].ints), 1);

  const guest = greeted(env, 'Guest');
  assert.equal(find(guest, 0, 0).total, 0);
  assert.equal(find(guest, 0, 1).total, 1);
});

test('character level, difficulty and other room attributes never stand in for World Level', () => {
  const env = makeLobby({ log: () => {} });
  roomOn(env, { world: 0, level: 0, ints: [[0x4e, 99], [0x50, 45], [0x52, 15]] });
  const guest = greeted(env, 'Guest');
  assert.equal(find(guest, 0, 0).total, 1);
  assert.equal(find(guest, 0, 1).total, 0);
});

test('a session keeps the room and its World Level opaque', () => {
  const env = makeLobby({ log: () => {} });
  const { host, room } = roomOn(env, { world: 0, level: 0 });
  const data = Buffer.alloc(16, 0x5a);
  data.writeBigUInt64LE(BigInt(room.id), 0);
  data.writeUInt32LE(room.world, 8);
  data.writeUInt16LE(1, 12);
  data[14] = room.slots;
  const made = host.call('session.create', { private: false, max: room.slots, data: data.toString('hex') });
  assert.equal(made.code, 'ok');

  const guest = greeted(env, 'Guest');
  const read = guest.call('session.data', { session: made.session });
  assert.equal(read.code, 'ok');
  assert.equal(read.data, data.toString('hex'));
  assert.equal(Buffer.from(read.data, 'hex').readUInt32LE(8), 0);
});

test('world 0 is valid and values outside the room field are refused', () => {
  const env = makeLobby({ log: () => {} });
  const host = greeted(env, 'Alpha');
  const first = host.call('room.create', { ...ROOM, world: 0 });
  assert.equal(first.code, 'ok');
  assert.equal(host.call('room.leave', { room: first.room.id }).code, 'ok');
  for (const bad of [-1, 0x10000, 'zero', null]) {
    assert.equal(host.call('room.create', { ...ROOM, world: bad }).code, 'bad_request');
  }
});

test('a persisted World Level 1 room keeps world 0 and attribute 0x4f', () => {
  const env = makeLobby({ log: () => {} });
  const { room } = roomOn(env, { world: 0, level: 0, slots: 2 });
  const row = env.lobby.roomRow(room.id);
  assert.equal(row.world, 0);
  assert.equal(worldLevelIn(JSON.parse(row.ints)), 0);
  assert.equal(row.slots, 2);
});
