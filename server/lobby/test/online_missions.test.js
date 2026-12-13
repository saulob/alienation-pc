// INV-N6F842: the UNX online-mission service, read from the lobby's own rooms.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { ONLINE_MISSION_REQUESTS, UNX_CAPABILITY } from '../src/unx.js';
import { MISSION_LIMITS } from '../src/online_missions.js';
import { ROOM, makeLobby } from './harness.js';

const PUBLIC = 0x04000000;
const HIDDEN = 0x14000000;
const BUILD = 'CUSA00062-1.06';
const ID = '113216523-2026-12-06T10:00:00.00Z-Player-0a0b0c';

function description({ allowed = true, invaders = 0, friendsOnly = false } = {}) {
  const flags = (friendsOnly ? 1 : 0) | (allowed ? 2 : 0) | ((invaders & 3) << 2);
  return [0x55, '02' + flags.toString(16).padStart(2, '0') + '00'.repeat(0x6e)];
}

function roomOf({ world = 2, hardcore = false, ...options } = {}) {
  return { ...ROOM, ints: [[0x4c, 3], [0x4d, hardcore ? 1 : 0], [0x4f, world]], bin_ext: [description(options)] };
}

// The help_call the host's game sends (Network_Manager): its own fields, and the room description as metadata.
function helpCall(extra = {}) {
  return { base_type: 'story_mission', base_id: '7', host_platform: 'ps4', max_members: 4, random_seed: 99, difficulty: 2,
    world_level: 2, current_level: 'lvl_a', level_phase: 0, active_challenges: 0, invasion_allowed: true, friends_only: false,
    is_private: false, matchmaking_value: 10, metadata: { server_id: 1, test_mode: false, owner_id: 'Host', '0x7765a245': 4097 },
    ...extra };
}

let nextIp = 40;
function player(env, name, { mode = 'normal', build = BUILD, login = true } = {}) {
  const client = env.connect(`198.51.100.${nextIp++}`);
  assert.equal(client.hello({ name, build }).code, 'ok');
  if (login) {
    const reply = client.call('unx.request', { req: 'login', build,
      data: { character: { id: `${ID}-${name}`, armor: 'x', level: 10, game_mode: mode } }, client: { integrity: 0 } });
    assert.equal(reply.code, 'ok');
    client.playerId = reply.result.id;
  }
  return client;
}

const unx = (client, req, data) => client.call('unx.request', { req, ...(data !== undefined && { data }) });

function host(env, { room = {}, flags = PUBLIC, data = {}, name = 'Host', mode } = {}) {
  const h = player(env, name, { mode });
  const created = h.call('room.create', { ...roomOf(room), flags });
  assert.equal(created.code, 'ok');
  h.room = created.room.id;
  const reply = unx(h, 'createOnlineMission', helpCall(data));
  return { h, reply };
}

function view(client, world) {
  const reply = unx(client, 'startViewingOnlineMissions', { matchmaking_value: 10, ...(world !== undefined && { world_level: world }) });
  assert.equal(reply.status, 'ok');
  return reply;
}

const missionEvents = (client) => client.events('unx.event').map((e) => [e.event, e.data]);
const kinds = (client) => missionEvents(client).map(([event, data]) => `${event} ${data.id}`);

test('the capability offers the online-mission requests', () => {
  for (const req of ONLINE_MISSION_REQUESTS) assert.ok(UNX_CAPABILITY.requests.includes(req), req);
});

test('a host creates a mission and a viewer gets the record built from the room', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  assert.equal(reply.code, 'ok');
  assert.equal(reply.status, 'ok');
  assert.ok(Number.isInteger(reply.result.id) && reply.result.id > 0);
  assert.match(reply.note, /^online mission \d+ for room \d+ \(story_mission 7\)$/);
  const v = player(env, 'Viewer');
  assert.match(view(v, 2).note, /: 1 listed$/);
  const [[event, record]] = missionEvents(v);
  assert.equal(event, 'onlineMissionAvailable');
  assert.equal(record.id, reply.result.id);
  // The game's player cache takes string ids only: a number here makes Data's add_online_mission fail silently.
  assert.equal(record.host_player_id, String(h.playerId));
  assert.equal(record.host_user_id, 'Host');
  // The game seats the host from host_id; members are the others only (a lone host is 1/4, never listed twice).
  assert.deepEqual(record.members, []);
  assert.deepEqual(record.metadata, helpCall().metadata);
  assert.equal(record.base_type, 'story_mission');
  assert.equal(record.base_id, '7');
  assert.equal(record.invasion_allowed, true);
  assert.ok(!('lifetime' in record) && !('psn' in record));
});

test('the host fields the server owns are never taken from the request', () => {
  const env = makeLobby({ log: () => {} });
  const { h } = host(env, { data: { id: 5, host_player_id: 999, members: [{ player_id: 999, user_id: 'X' }], psn: true, lifetime: 60 } });
  const v = player(env, 'Viewer');
  view(v);
  const [[, record]] = missionEvents(v);
  assert.notEqual(record.id, 5);
  assert.equal(record.host_player_id, String(h.playerId));
  assert.deepEqual(record.members, []);
  assert.ok(!('lifetime' in record) && !('psn' in record));
});

test('create is refused without a hosted room, a UNX login, the mission fields, or for a private squad', () => {
  const env = makeLobby({ log: () => {} });
  const lone = player(env, 'Lone');
  assert.equal(unx(lone, 'createOnlineMission', helpCall()).status, 'bad_req');
  const guest = player(env, 'Guest', { login: false });
  assert.equal(guest.call('room.create', { ...roomOf(), flags: PUBLIC }).code, 'ok');
  assert.equal(unx(guest, 'createOnlineMission', helpCall()).status, 'bad_req');
  const { reply: priv } = host(env, { name: 'Priv', data: { is_private: true } });
  assert.equal(priv.status, 'bad_req');
  const { reply: bare } = host(env, { name: 'Bare', data: { metadata: undefined } });
  assert.equal(bare.status, 'bad_req');
  const { reply: big } = host(env, { name: 'Big', data: { pad: 'x'.repeat(MISSION_LIMITS.dataChars) } });
  assert.equal(big.status, 'bad_req');
  const v = player(env, 'Viewer');
  assert.match(view(v).note, /: 0 listed$/);
});

test('members joining and leaving update the record, an invader is marked, the host leaving ends it', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  const id = reply.result.id;
  const v = player(env, 'Viewer');
  view(v);
  assert.deepEqual(kinds(v), [`onlineMissionAvailable ${id}`]);
  const mate = player(env, 'Mate');
  assert.equal(mate.call('room.join', { room: h.room }).code, 'ok');
  const [[event, record]] = missionEvents(v);
  assert.equal(event, 'onlineMissionUpdated');
  assert.deepEqual(record.members, [{ player_id: String(mate.playerId), user_id: 'Mate' }]);
  assert.notEqual(String(mate.playerId), record.host_player_id);
  const invader = player(env, 'Invader');
  assert.equal(invader.call('room.join', { room: h.room, role: 'invader' }).code, 'ok');
  const [[, invaded]] = missionEvents(v);
  assert.deepEqual(invaded.members.find((m) => m.user_id === 'Invader'), { player_id: String(invader.playerId), user_id: 'Invader', is_invader: true });
  assert.equal(invader.call('room.leave', { room: h.room }).code, 'ok');
  const [[, after]] = missionEvents(v);
  assert.deepEqual(after.members.map((m) => m.user_id), ['Mate']);
  // The invader seat is free again: the next invasion is seated and listed once.
  const second = player(env, 'Second');
  assert.equal(second.call('room.join', { room: h.room, role: 'invader' }).code, 'ok');
  const [[, again]] = missionEvents(v);
  assert.deepEqual(again.members.map((m) => [m.user_id, m.is_invader === true]), [['Mate', false], ['Second', true]]);
  assert.equal(second.call('room.leave', { room: h.room }).code, 'ok');
  missionEvents(v);
  assert.equal(h.call('room.leave', { room: h.room }).code, 'ok');
  assert.deepEqual(missionEvents(v), [['onlineMissionDeleted', { id }]]);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM online_missions').n, 0);
});

test('a full room leaves the list and comes back as created when a seat frees', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env, { room: {} });
  const id = reply.result.id;
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  const mates = ['A', 'B', 'C'].map((n) => player(env, n));
  for (const m of mates) assert.equal(m.call('room.join', { room: h.room }).code, 'ok');
  assert.deepEqual(kinds(v), [`onlineMissionUpdated ${id}`, `onlineMissionUpdated ${id}`, `onlineMissionDeleted ${id}`]);
  assert.equal(mates[2].call('room.leave', { room: h.room }).code, 'ok');
  assert.deepEqual(kinds(v), [`onlineMissionCreated ${id}`]);
});

test('hidden, closed and friends-only rooms follow the room, never the request', () => {
  const env = makeLobby({ log: () => {} });
  host(env, { name: 'Hidden', flags: HIDDEN });
  const { h: friendly } = host(env, { name: 'Friendly', room: { friendsOnly: true }, data: { friends_only: false } });
  const stranger = player(env, 'Stranger');
  assert.match(view(stranger).note, /: 0 listed$/);
  const pal = player(env, 'Pal');
  env.lobby.makeFriends(pal.account, friendly.account);
  view(pal);
  const [[, record]] = missionEvents(pal);
  assert.equal(record.host_user_id, 'Friendly');
  assert.equal(record.friends_only, true);
  assert.equal(friendly.call('room.set_internal', { room: friendly.room, flag_mask: 0x40000000, flag_value: 0x40000000 }).code, 'ok');
  assert.deepEqual(missionEvents(pal).map(([e]) => e), ['onlineMissionDeleted']);
});

test('build, world level and game mode filter as the game room search does; the own room is never listed', () => {
  const env = makeLobby({ log: () => {} });
  const { h } = host(env, { room: { world: 3 } });
  host(env, { name: 'Hard', room: { hardcore: true }, mode: 'hardcore' });
  assert.match(view(player(env, 'Old', { build: 'CUSA00062-1.00' })).note, /: 0 listed$/);
  assert.match(view(player(env, 'W2'), 2).note, /: 0 listed$/);
  assert.match(view(player(env, 'W3'), 3).note, /: 1 listed$/);
  assert.match(view(player(env, 'Any')).note, /: 1 listed$/);
  assert.match(view(player(env, 'Hc', { mode: 'hardcore' })).note, /: 1 listed$/);
  assert.match(view(h).note, /: 0 listed$/);
});

test('invasion state follows the room description', () => {
  const env = makeLobby({ log: () => {} });
  const { h } = host(env);
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  assert.equal(h.call('room.set_external', { room: h.room, bin_ext: [description({ allowed: false })] }).code, 'ok');
  const [[event, record]] = missionEvents(v);
  assert.equal(event, 'onlineMissionUpdated');
  assert.equal(record.invasion_allowed, false);
});

// alpha 022 / bravo 019: createOnlineMission said false (its one copy of help_call) while the description, rebuilt from
// help_call after every option change, said true and the host's own admission seated the invader.
test('the live room description decides invasion; the create copy only stands in without one', () => {
  const env = makeLobby({ log: () => {} });
  const { h } = host(env, { data: { invasion_allowed: false } });
  const v = player(env, 'Viewer');
  view(v);
  const [[, record]] = missionEvents(v);
  assert.equal(record.invasion_allowed, true);
  const listed = () => v.call('rooms.list').rooms.find((r) => r.host === 'Host');
  assert.deepEqual([listed().invasion, listed().invadable], ['allowed', true]);

  // The host turns invasion off in the game, then on again: each change reaches the viewer and the admission.
  assert.equal(h.call('room.set_external', { room: h.room, bin_ext: [description({ allowed: false })] }).code, 'ok');
  assert.deepEqual(missionEvents(v).map(([e, d]) => [e, d.invasion_allowed]), [['onlineMissionUpdated', false]]);
  assert.deepEqual([listed().invasion, listed().invadable], ['disabled', false]);
  assert.equal(player(env, 'Early').call('room.join', { room: h.room, role: 'invader' }).code, 'invasion_disabled');
  assert.equal(h.call('room.set_external', { room: h.room, bin_ext: [description()] }).code, 'ok');
  assert.deepEqual(missionEvents(v).map(([e, d]) => [e, d.invasion_allowed]), [['onlineMissionUpdated', true]]);
  assert.equal(player(env, 'Invader').call('room.join', { room: h.room, role: 'invader' }).code, 'ok');
  assert.equal(player(env, 'Another').call('room.join', { room: h.room, role: 'invader' }).code, 'invader_present');

  // Cooperative Join does not depend on the permission.
  const closed = host(env, { name: 'Closed', room: { allowed: false }, data: { invasion_allowed: true } });
  view(v);
  const [[, off]] = missionEvents(v).filter(([, d]) => d.host_user_id === 'Closed');
  assert.equal(off.invasion_allowed, false);
  assert.equal(player(env, 'Mate').call('room.join', { room: closed.h.room }).code, 'ok');
});

test('only the host updates, with the level fields alone, and duplicates send nothing', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  const id = reply.result.id;
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  assert.equal(unx(v, 'updateOnlineMission', { id, current_level: 'x' }).status, 'bad_req');
  assert.equal(unx(h, 'updateOnlineMission', { id: id + 50, current_level: 'x' }).status, 'bad_req');
  assert.equal(unx(h, 'updateOnlineMission', { id, current_level: 'lvl_b', level_phase: 1, random_seed: 7, base_id: '9' }).status, 'ok');
  const [[event, record]] = missionEvents(v);
  assert.equal(event, 'onlineMissionUpdated');
  assert.deepEqual([record.current_level, record.level_phase, record.random_seed, record.base_id], ['lvl_b', 1, 7, '7']);
  assert.equal(unx(h, 'updateOnlineMission', { id, current_level: 'lvl_b', level_phase: 1, random_seed: 7 }).status, 'ok');
  view(v);
  assert.deepEqual(missionEvents(v), []);
});

test('a room change that leaves a view unchanged writes nothing for that viewer', () => {
  const env = makeLobby({ log: () => {} });
  host(env);
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  const sql = env.lobby.missions.sql;
  let writes = 0;
  env.lobby.missions.sql = new Proxy(sql, {
    get: (target, key) => key !== 'run' ? Reflect.get(target, key) : (query, ...args) => {
      if (query.startsWith('UPDATE online_mission_viewers')) ++writes;
      return target.run(query, ...args);
    },
  });
  const quiet = player(env, 'Quiet');
  const hidden = quiet.call('room.create', { ...roomOf(), flags: HIDDEN });
  assert.equal(player(env, 'Guest').call('room.join', { room: hidden.room.id }).code, 'ok');
  assert.deepEqual([missionEvents(v), writes], [[], 0]);
  host(env, { name: 'Second' });
  assert.deepEqual([kinds(v).length, writes], [1, 1]);
});

test('a host creating again replaces its mission; leaving the mission ends it', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  const first = reply.result.id;
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  const again = unx(h, 'createOnlineMission', helpCall());
  assert.match(again.note, new RegExp(`replacing ${first}\\)$`));
  assert.deepEqual(kinds(v), [`onlineMissionCreated ${again.result.id}`, `onlineMissionDeleted ${first}`]);
  const mate = player(env, 'Mate');
  assert.equal(mate.call('room.join', { room: h.room }).code, 'ok');
  missionEvents(v);
  assert.match(unx(mate, 'joinOnlineMission', { id: again.result.id }).note, /^joined online mission \d+$/);
  assert.equal(unx(mate, 'leaveOnlineMission').status, 'ok');
  assert.deepEqual(missionEvents(v), []);
  assert.match(unx(h, 'leaveOnlineMission').note, /ended by its host$/);
  assert.deepEqual(kinds(v), [`onlineMissionDeleted ${again.result.id}`]);
});

test('stop viewing ends the events; a reconnected viewer gets a new snapshot', () => {
  const env = makeLobby({ log: () => {} });
  const { h } = host(env);
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  assert.match(unx(v, 'stopViewingOnlineMissions').note, /\(1 were listed\)$/);
  assert.equal(player(env, 'Mate').call('room.join', { room: h.room }).code, 'ok');
  assert.deepEqual(missionEvents(v), []);
  v.drop();
  const back = player(env, 'Viewer');
  view(back);
  assert.deepEqual(missionEvents(back).map(([e]) => e), ['onlineMissionAvailable']);
});

// The game empties its list after every successful login (remove_all_online_missions) and the view it starts next must
// carry the whole list; a mission that ended while it was away must not come back.
test('a new UNX login starts the next view from the whole current list', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  const { h: gone, reply: goneReply } = host(env, { name: 'Gone' });
  const v = player(env, 'Viewer');
  view(v);
  assert.deepEqual(kinds(v).sort(), [`onlineMissionAvailable ${goneReply.result.id}`, `onlineMissionAvailable ${reply.result.id}`].sort());
  const relogin = v.call('unx.request', { req: 'login', build: BUILD,
    data: { character: { id: `${ID}-Viewer`, armor: 'x', level: 10, game_mode: 'normal' } }, client: { integrity: 0 } });
  assert.equal(relogin.status, 'ok');
  assert.equal(gone.call('room.leave', { room: gone.room }).code, 'ok');
  assert.equal(player(env, 'Mate').call('room.join', { room: h.room }).code, 'ok');
  assert.deepEqual(missionEvents(v), []);
  view(v);
  const events = missionEvents(v);
  assert.deepEqual(events.map(([e, d]) => [e, d.id]), [['onlineMissionAvailable', reply.result.id]]);
  assert.deepEqual(events[0][1].members.map((m) => m.user_id), ['Mate']);
  view(v);
  assert.deepEqual(missionEvents(v), []);
});

test('a disconnected host keeps the mission through the seat grace, then it is deleted', () => {
  const env = makeLobby({ log: () => {} });
  const { h, reply } = host(env);
  const v = player(env, 'Viewer');
  view(v);
  missionEvents(v);
  h.drop();
  assert.deepEqual(missionEvents(v), []);
  env.advance(10 * 60 * 1000);
  assert.deepEqual(kinds(v), [`onlineMissionDeleted ${reply.result.id}`]);
});

test('the list stops at the game limit of 50', () => {
  const env = makeLobby({ log: () => {} });
  env.lobby.exempt = () => true;
  for (let i = 0; i < MISSION_LIMITS.listed + 2; i++) host(env, { name: `H${i}` });
  const v = player(env, 'Viewer');
  assert.match(view(v).note, new RegExp(`: ${MISSION_LIMITS.listed} listed$`));
});
