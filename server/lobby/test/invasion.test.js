// INV-D8C742: invasion admission and the launcher's invasion state, from the room description the game publishes.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { INVASION_REFUSALS, readDescription } from '../src/invasion.js';
import { Lobby } from '../src/lobby.js';
import { TALLIES } from '../src/metrics.js';
import { ROOM, makeLobby } from './harness.js';

const PUBLIC = 0x04000000;
const HIDDEN = 0x14000000;
const ID = '113216523-2026-12-03T10:00:00.00Z-Player-0a0b0c';

// Room attribute 0x55 as the game writes it: description version 2, then friends only (bit 0), invasion allowed
// (bit 1) and the invader count (bits 2-3), the rest of the 0x70 bytes as the game leaves them.
function description({ allowed = true, invaders = 0, friendsOnly = false, version = 2 } = {}) {
  const flags = (friendsOnly ? 1 : 0) | (allowed ? 2 : 0) | ((invaders & 3) << 2);
  return [0x55, version.toString(16).padStart(2, '0') + flags.toString(16).padStart(2, '0') + '00'.repeat(0x6e)];
}

function room(options = {}, hardcore = false) {
  return { ...ROOM, ints: [[0x4c, 3], [0x4d, hardcore ? 1 : 0], [0x4f, 2]], bin_ext: [description(options)] };
}

let nextIp = 20;
function greeted(env, name, build = 'CUSA00062-1.06') {
  const client = env.connect(`198.51.100.${nextIp++}`);
  assert.equal(client.hello({ name, build }).code, 'ok');
  return client;
}

function signedIn(env, name, { integrity = 0, mode = 'normal', level = 10, build = 'CUSA00062-1.06' } = {}) {
  const client = greeted(env, name, build);
  const reply = client.call('unx.request', { req: 'login', build,
    data: { character: { id: `${ID}-${name}`, armor: 'x', level, game_mode: mode } },
    client: { country: 'br', statistics: true, integrity } });
  assert.equal(reply.code, 'ok');
  return client;
}

// The host's game signs in to UNX before it hosts, so its player data is known (1.06's Invade Mission needs it).
function hosted(env, options, hardcore, flags = PUBLIC, { build = 'CUSA00062-1.06', level = 10 } = {}) {
  const host = signedIn(env, 'Host', { build, level });
  const created = host.call('room.create', { ...room(options, hardcore), flags });
  assert.equal(created.code, 'ok');
  return { host, id: created.room.id };
}

const list = (env) => greeted(env, 'Reader').call('rooms.list').rooms;

test('the description decodes only as the game writes it', () => {
  assert.deepEqual(readDescription([description()]), { friendsOnly: false, invasionAllowed: true, invaders: 0 });
  assert.deepEqual(readDescription([description({ allowed: false, invaders: 1, friendsOnly: true })]),
    { friendsOnly: true, invasionAllowed: false, invaders: 1 });
  assert.equal(readDescription([description({ version: 1 })]), null);
  assert.equal(readDescription([[0x56, '0202']]), null);
  assert.equal(readDescription([[0x55, '02']]), null);
  assert.equal(readDescription(undefined), null);
});

test('every refusal reason is a counted join failure', () => {
  for (const reason of INVASION_REFUSALS) assert.ok(TALLIES.join_failed.has(reason), reason);
  assert.ok(TALLIES.activity.has('invasions_admitted'));
});

test('hello offers the invasion capability', () => {
  const env = makeLobby({ log: () => {} });
  assert.deepEqual(env.connect().hello().capabilities.invasion, { version: 1 });
});

test('rooms.list shows allowed, disabled and active invasion from the host description', () => {
  const env = makeLobby({ log: () => {} });
  hosted(env, { allowed: true });
  hosted(env, { allowed: false });
  hosted(env, { allowed: true, invaders: 1 });
  hosted(env, { allowed: true }, true);
  const rows = list(env);
  assert.deepEqual(rows.map((r) => [r.invasion, r.invadable]),
    [['allowed', false], ['active', false], ['disabled', false], ['allowed', true]]);
});

test('a room that does not describe itself as the game does carries no invasion fields', () => {
  const env = makeLobby({ log: () => {} });
  const host = greeted(env, 'Plain');
  assert.equal(host.call('room.create', { ...ROOM, flags: PUBLIC }).code, 'ok');
  const [row] = list(env);
  assert.equal('invasion' in row, false);
  assert.equal('invadable' in row, false);
});

test('a verified Normal character is seated as the invader and the room then shows the invasion as active', () => {
  const env = makeLobby({ log: () => {} });
  const { host, id } = hosted(env, {});
  const invader = signedIn(env, 'Invader');
  const joined = invader.call('room.join', { room: id, role: 'invader' });
  assert.equal(joined.code, 'ok');
  const [row] = list(env);
  assert.deepEqual([row.invasion, row.invadable, row.players], ['active', false, 2]);
  // The host's game learns who the invader is; a cooperative member carries no role.
  assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), ['invader']);
  signedIn(env, 'Friend').call('room.join', { room: id });
  assert.deepEqual(host.events('room.member_joined').map((e) => e.member.role), [undefined]);
});

test('the host rules refuse an invader: disabled, another game mode, unknown description, private room', () => {
  const env = makeLobby({ log: () => {} });
  const invader = signedIn(env, 'Invader');
  const cases = [
    [hosted(env, { allowed: false }).id, 'invasion_disabled'],
    [hosted(env, {}, true).id, 'mode_mismatch'],
    [hosted(env, { version: 1 }).id, 'invasion_unknown'],
    [hosted(env, {}, false, HIDDEN).id, 'not_public'],
  ];
  for (const [id, code] of cases) assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, code);
});

test('a second invader is refused, whether the first is seated here or announced by the host', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  assert.equal(signedIn(env, 'First').call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(signedIn(env, 'Second').call('room.join', { room: id, role: 'invader' }).code, 'invader_present');
  const { id: announced } = hosted(env, { invaders: 1 });
  assert.equal(signedIn(env, 'Third').call('room.join', { room: announced, role: 'invader' }).code, 'invader_present');
});

test('two invaders asking at once: the first seated wins, the other is refused, no seat is taken twice', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const a = signedIn(env, 'Alpha');
  const b = signedIn(env, 'Bravo');
  const answers = [a, b].map((c) => c.call('room.join', { room: id, role: 'invader' }).code);
  assert.deepEqual(answers.sort(), ['invader_present', 'ok']);
  const rows = env.host.sql.all('SELECT role FROM members WHERE room = ?', Number(id));
  assert.deepEqual(rows.map((r) => r.role).sort(), ['', 'invader']);
});

test('only a verified Normal character may invade', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  assert.equal(greeted(env, 'NoLogin').call('room.join', { room: id, role: 'invader' }).code, 'not_eligible');
  assert.equal(signedIn(env, 'Unknown', { integrity: 4 }).call('room.join', { room: id, role: 'invader' }).code, 'not_eligible');
  assert.equal(signedIn(env, 'Cheated', { integrity: 1 }).call('room.join', { room: id, role: 'invader' }).code, 'not_eligible');
  assert.equal(signedIn(env, 'Hard', { mode: 'hardcore' }).call('room.join', { room: id, role: 'invader' }).code, 'not_normal');
});

test('a full room refuses the invader as full; an unknown role is a bad request', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  for (const name of ['Two', 'Three', 'Four']) assert.equal(greeted(env, name).call('room.join', { room: id }).code, 'ok');
  assert.equal(signedIn(env, 'Late').call('room.join', { room: id, role: 'invader' }).code, 'full');
  const { id: other } = hosted(env, {});
  assert.equal(greeted(env, 'Odd').call('room.join', { room: other, role: 'boss' }).code, 'bad_request');
});

test('cooperative joins are unchanged: no role, the cooperative role, and an invasion-disabled room', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, { allowed: false });
  assert.equal(greeted(env, 'Old').call('room.join', { room: id }).code, 'ok');
  assert.equal(greeted(env, 'New').call('room.join', { room: id, role: 'cooperative' }).code, 'ok');
  const roles = env.host.sql.all('SELECT role FROM members WHERE room = ?', Number(id)).map((r) => r.role);
  assert.deepEqual(roles, ['', '', '']);
});

test('the invader leaving or dropping frees the seat and the invasion for the next one', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const first = signedIn(env, 'First');
  assert.equal(first.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(first.call('room.leave', { room: id }).code, 'ok');
  const second = signedIn(env, 'Second');
  assert.equal(second.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  second.drop();
  env.advance(31_000);
  assert.equal(signedIn(env, 'Third').call('room.join', { room: id, role: 'invader' }).code, 'ok');
  const [row] = list(env);
  assert.equal(row.players, 2);
});

test('the invader leaving keeps the cooperative squad and its host', () => {
  const env = makeLobby({ log: () => {} });
  const { host, id } = hosted(env, {});
  assert.equal(greeted(env, 'Mate').call('room.join', { room: id }).code, 'ok');
  const invader = signedIn(env, 'Invader');
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  host.events('room.member_left');
  assert.equal(invader.call('room.leave', { room: id }).code, 'ok');
  assert.equal(host.events('room.owner').length, 0);
  const [row] = list(env);
  assert.deepEqual([row.host, row.players, row.invasion], ['Host', 2, 'allowed']);
});

// ---- INV-E7B319 ----
const score = (client, board, value) => client.call('unx.request', { req: 'score.record', board, score: value, info: '' });

test('an attribute shorter than the structure, with a stray character or an odd length is ambiguous', () => {
  const whole = description()[1];
  assert.notEqual(readDescription([[0x55, whole]]), null);
  assert.equal(readDescription([[0x55, whole.slice(0, 0x3c * 2 - 2)]]), null);
  assert.equal(readDescription([[0x55, '0202']]), null);
  assert.equal(readDescription([[0x55, whole.slice(0, -1)]]), null);
  assert.equal(readDescription([[0x55, `${whole.slice(0, 20)}zz${whole.slice(22)}`]]), null);
  assert.notEqual(readDescription([[0x55, whole.slice(0, 0x3c * 2)]]), null);
});

test('a truncated description is refused as unknown and the room carries no invasion fields', () => {
  const env = makeLobby({ log: () => {} });
  const host = greeted(env, 'Host');
  const created = host.call('room.create', { ...ROOM, ints: [[0x4d, 0]], bin_ext: [[0x55, '0202']], flags: PUBLIC });
  assert.equal(created.code, 'ok');
  assert.equal(signedIn(env, 'Invader').call('room.join', { room: created.room.id, role: 'invader' }).code, 'invasion_unknown');
  assert.equal('invasion' in list(env)[0], false);
});

test('the host changing the invasion permission is honoured at the next admission and never unseats the invader', () => {
  const env = makeLobby({ log: () => {} });
  const { host, id } = hosted(env, {});
  const off = description({ allowed: false });
  assert.equal(host.call('room.set_external', { room: id, bin_ext: [off] }).code, 'ok');
  assert.equal(signedIn(env, 'Early').call('room.join', { room: id, role: 'invader' }).code, 'invasion_disabled');
  assert.equal(host.call('room.set_external', { room: id, bin_ext: [description()] }).code, 'ok');
  const invader = signedIn(env, 'Seated');
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(host.call('room.set_external', { room: id, bin_ext: [off] }).code, 'ok');
  assert.deepEqual(env.host.sql.all('SELECT role FROM members WHERE room = ? ORDER BY member', Number(id)).map((r) => r.role), ['', 'invader']);
});

test('the host dropping while an invader is seated keeps the one invader until the squad is gone', () => {
  const env = makeLobby({ log: () => {} });
  const { host, id } = hosted(env, {});
  assert.equal(signedIn(env, 'Invader').call('room.join', { room: id, role: 'invader' }).code, 'ok');
  host.drop();
  env.advance(31_000);
  assert.equal(signedIn(env, 'Next').call('room.join', { room: id, role: 'invader' }).code, 'invader_present');
});

test('a seat held through a lost connection keeps the invader, and a late reservation does not', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const invader = signedIn(env, 'Invader');
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  invader.drop();
  env.advance(10_000);
  assert.equal(signedIn(env, 'Early').call('room.join', { room: id, role: 'invader' }).code, 'invader_present');
  env.advance(25_000);
  assert.equal(signedIn(env, 'Late').call('room.join', { room: id, role: 'invader' }).code, 'ok');
});

test('a refused invader is not seated and does not change the squad', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  assert.equal(signedIn(env, 'Cheated', { integrity: 1 }).call('room.join', { room: id, role: 'invader' }).code, 'not_eligible');
  assert.equal(env.host.sql.all('SELECT role FROM members WHERE room = ?', Number(id)).length, 1);
  assert.equal(env.host.sql.all('SELECT account FROM invasion_encounters').length, 0);
  assert.equal(signedIn(env, 'Honest').call('room.join', { room: id, role: 'invader' }).code, 'ok');
});

test('Invasion and Defense scores need an encounter: invader, host and seated defenders, for a day', () => {
  const env = makeLobby({ log: () => {} });
  const { host, id } = hosted(env, {});
  const stranger = signedIn(env, 'Stranger');
  const invader = signedIn(env, 'Invader');
  const mate = signedIn(env, 'Mate');
  const late = signedIn(env, 'Late');
  assert.deepEqual(score(invader, 12, 100).result, { recorded: false, encounter: false });
  assert.equal(mate.call('room.join', { room: id }).code, 'ok');
  assert.deepEqual(score(mate, 13, 5).result, { recorded: false, encounter: false });
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(score(invader, 12, 100).result.recorded, true);
  assert.equal(score(mate, 13, 5).result.recorded, true);
  assert.equal(score(host, 13, 7).code, 'ok');
  assert.equal(late.call('room.join', { room: id }).code, 'ok');
  assert.equal(score(late, 13, 3).result.recorded, true);
  assert.deepEqual(score(stranger, 12, 100).result, { recorded: false, encounter: false });
  assert.deepEqual(score(stranger, 13, 100).result, { recorded: false, encounter: false });
  assert.equal(score(stranger, 2, 100).result.recorded, true);
  env.advance(24 * 3600 * 1000 + 1000);
  assert.deepEqual(score(invader, 12, 200).result, { recorded: false, encounter: false });
});

test('scores keep the highest, ignore a repeat and still exclude a modified character', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const invader = signedIn(env, 'Invader');
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(score(invader, 12, 100).result.recorded, true);
  assert.equal(score(invader, 12, 100).result.recorded, false);
  assert.equal(score(invader, 12, 90).result.recorded, false);
  assert.equal(score(invader, 12, 250).result.recorded, true);
  const [best] = env.host.sql.all('SELECT score FROM unx_scores WHERE board = 12');
  assert.equal(best.score, 250);
  const { id: other } = hosted(env, {});
  const cheat = signedIn(env, 'Cheat', { integrity: 1 });
  assert.equal(cheat.call('room.join', { room: other }).code, 'ok');
  assert.equal(signedIn(env, 'Fair').call('room.join', { room: other, role: 'invader' }).code, 'ok');
  assert.deepEqual(score(cheat, 13, 10).result, { recorded: false, excluded: true });
});

test('a database made before the invasion role gains the role and the encounter table and keeps its squads and scores', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const mate = signedIn(env, 'Mate');
  assert.equal(mate.call('room.join', { room: id }).code, 'ok');
  assert.equal(score(mate, 2, 40).result.recorded, true);
  env.host.sql.run('ALTER TABLE members DROP COLUMN role');
  env.host.sql.run('DROP TABLE invasion_encounters');
  env.host.sql.run('ALTER TABLE members DROP COLUMN admission');
  env.host.sql.run(`UPDATE meta SET v = '13' WHERE k = 'schema'`);
  const upgraded = new Lobby(env.host);
  assert.equal(upgraded.meta('schema'), '19');
  assert.deepEqual(env.host.sql.all('SELECT role FROM members WHERE room = ?', Number(id)).map((r) => r.role), ['', '']);
  assert.equal(env.host.sql.all('SELECT score FROM unx_scores WHERE board = 2')[0].score, 40);
  assert.equal(env.host.sql.all('SELECT account FROM invasion_encounters').length, 0);
  assert.equal(new Lobby(env.host).meta('schema'), '19');
});

// INV-M4C872: the game's Invade Mission tests Data.game_mode == 'normal' (all three builds), and its room list holds only
// rooms of the viewer's own mode, so no character ever invades a Hardcore squad.
test('only a Normal character invades, only a Normal squad; Hardcore squads are listed but not invadable', () => {
  const env = makeLobby({ log: () => {} });
  const { id: hard } = hosted(env, {}, true);
  const { id: normal } = hosted(env, {}, false);
  const rows = list(env);
  assert.equal(rows.length, 2);
  const hardRow = rows.find((r) => r.ints.some(([attr, value]) => attr === 0x4d && value === 1));
  const normalRow = rows.find((r) => r !== hardRow);
  assert.equal(hardRow.invasion, 'allowed');
  assert.equal(hardRow.invadable, false);
  assert.equal(normalRow.invadable, true);
  assert.equal(signedIn(env, 'NormalOne').call('room.join', { room: hard, role: 'invader' }).code, 'mode_mismatch');
  assert.equal(signedIn(env, 'HardOne', { mode: 'hardcore' }).call('room.join', { room: normal, role: 'invader' }).code, 'not_normal');
  assert.equal(signedIn(env, 'HardTwo', { mode: 'hardcore' }).call('room.join', { room: hard, role: 'invader' }).code, 'not_normal');
  assert.equal(signedIn(env, 'HardMate', { mode: 'hardcore' }).call('room.join', { room: hard }).code, 'ok');
});

test('the invader may record the Invasion board and a defender the Defense board, not the other way round', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {});
  const invader = signedIn(env, 'Invader');
  const mate = signedIn(env, 'Mate');
  assert.equal(mate.call('room.join', { room: id }).code, 'ok');
  assert.equal(invader.call('room.join', { room: id, role: 'invader' }).code, 'ok');
  assert.equal(score(invader, 12, 10).result.recorded, true);
  assert.deepEqual(score(invader, 13, 10).result, { recorded: false, encounter: false });
  assert.equal(score(mate, 13, 10).result.recorded, true);
  assert.deepEqual(score(mate, 12, 10).result, { recorded: false, encounter: false });
});

// INV-R6E819: Invade Mission's own per-build conditions, the same for the launcher's Invade and Find Invasion.
test('1.00 and CUSA04430 seat an invader only beside fewer than three members, and list such squads only', () => {
  for (const build of ['CUSA00062-1.00', 'CUSA04430-1.00']) {
    const env = makeLobby({ log: () => {} });
    const { id } = hosted(env, {}, false, PUBLIC, { build });
    assert.equal(signedIn(env, 'Mate', { build }).call('room.join', { room: id }).code, 'ok');
    const reader = (name) => greeted(env, name, build).call('rooms.list').rooms[0];
    assert.equal(reader('ReaderTwo').invadable, true);
    assert.equal(signedIn(env, 'MateTwo', { build }).call('room.join', { room: id }).code, 'ok');
    assert.equal(reader('ReaderThree').invadable, false);
    assert.equal(signedIn(env, 'Invader', { build }).call('room.join', { room: id, role: 'invader' }).code, 'squad_size', build);
  }
});

test('1.06 seats an invader only with the host known and at most one level above the host', () => {
  const env = makeLobby({ log: () => {} });
  const { id } = hosted(env, {}, false, PUBLIC, { level: 10 });
  assert.equal(signedIn(env, 'TooHigh', { level: 12 }).call('room.join', { room: id, role: 'invader' }).code, 'level_gap');
  assert.equal(signedIn(env, 'OneAbove', { level: 11 }).call('room.join', { room: id, role: 'invader' }).code, 'ok');
  const unknownHost = greeted(env, 'Anonymous');
  const created = unknownHost.call('room.create', { ...room({}), flags: PUBLIC });
  assert.equal(created.code, 'ok');
  assert.equal(signedIn(env, 'Lower', { level: 3 }).call('room.join', { room: created.room.id, role: 'invader' }).code,
    'host_unknown');
  const three = hosted(env, {}, false, PUBLIC, { level: 10 });
  for (const mate of ['MateA', 'MateB']) assert.equal(signedIn(env, mate).call('room.join', { room: three.id }).code, 'ok');
  assert.equal(signedIn(env, 'Fourth', { level: 10 }).call('room.join', { room: three.id, role: 'invader' }).code, 'ok');
});
