// Invasion (player versus player) as the game's own scripts define it (docs/ONLINE.md, Invasion): the host's room
// description says whether invasion is allowed and how many invaders the squad has, one invader at most, Normal mode
// only. The game's host still runs its own admission; this module keeps the lobby from seating an invader the host
// would refuse and from seating two invaders at once.
import { INTEGRITY_NOW, RECOVERIES, unsettledBy } from './recovery.js';
import { competitive } from './unx.js';

export const INVASION_CAPABILITY = { version: 1 };

// The room description is room attribute 0x55; its first 0x3c bytes are what the game's
// network_room_compress_binary_attribute packs: byte 0 the description version (2), byte 1 bit 0 friends only,
// bit 1 invasion allowed, bits 2-3 the invader count.
const DESCRIPTION_ATTR = 0x55;
const DESCRIPTION_VERSION = 2;
const GAME_MODE_ATTR = 0x4d;
const HARDCORE_BIT = 1;
export const MAX_INVADERS = 1;

export const INVADER = 'invader';
export const INVASION_REFUSALS = ['invasion_unknown', 'invasion_disabled', 'invader_present', 'mode_mismatch', 'not_public',
  'not_eligible', 'not_normal', 'squad_size', 'host_unknown', 'level_gap'];

// Invade Mission's own conditions per build (Missions.Mission_Details): CUSA00062 1.00 and CUSA04430 1.00 offer it only for
// a squad of fewer than three; 1.06 only when the host's player data is known and the invader is at most one level above
// the host. The level each side reports at its UNX login is that same value, the armor's upgrade level.
const SMALL_SQUAD_BUILDS = new Set(['CUSA00062-1.00', 'CUSA04430-1.00']);
const HOST_LEVEL_BUILDS = new Set(['CUSA00062-1.06']);
export const SMALL_SQUAD_LIMIT = 3;
const squadTooLarge = (room, members) => SMALL_SQUAD_BUILDS.has(room.build) && members.length >= SMALL_SQUAD_LIMIT;

// An attribute shorter than the structure, or one with a byte that is not hexadecimal, is ambiguous: no invasion.
const DESCRIPTION_BYTES = 0x3c;

export function readDescription(binExt) {
  const attr = Array.isArray(binExt) ? binExt.find((a) => Array.isArray(a) && a[0] === DESCRIPTION_ATTR) : null;
  const hex = attr && typeof attr[1] === 'string' ? attr[1] : '';
  if (hex.length < DESCRIPTION_BYTES * 2 || hex.length % 2 !== 0 || !/^[0-9a-f]+$/i.test(hex)) return null;
  if (parseInt(hex.slice(0, 2), 16) !== DESCRIPTION_VERSION) return null;
  const flags = parseInt(hex.slice(2, 4), 16);
  return { friendsOnly: (flags & 1) === 1, invasionAllowed: (flags & 2) === 2, invaders: (flags >> 2) & 3 };
}

function hardcore(ints) {
  const mode = Array.isArray(ints) ? ints.find((a) => Array.isArray(a) && a[0] === GAME_MODE_ATTR) : null;
  return mode ? (mode[1] & HARDCORE_BIT) === HARDCORE_BIT : false;
}

// The game lists rooms of the viewer's own game mode only and refuses a join of the other; Normal and Hardcore never mix.
// Its Invade Mission is offered only to a Normal character, so a Hardcore squad is never invaded.
export const modeOf = (ints) => (hardcore(ints) ? 'hardcore' : 'normal');

// What the launcher's room list shows: null when the room does not describe itself the way the game does.
export function invasionOf(room, members, isPublic) {
  const description = readDescription(JSON.parse(room.bin_ext));
  if (!description) return null;
  const invaders = Math.max(description.invaders, members.filter((m) => m.role === INVADER).length);
  const allowed = description.invasionAllowed;
  const state = invaders > 0 ? 'active' : allowed ? 'allowed' : 'disabled';
  const normal = modeOf(JSON.parse(room.ints)) === 'normal';
  const invadable = state === 'allowed' && isPublic && normal && members.length < room.slots && !squadTooLarge(room, members);
  return { state, invadable };
}

// Every character a connection may be playing: the one of its own login (`hero`), or without one all of the account's.
export function charactersOf(sql, account, hero) {
  const columns = `SELECT ${INTEGRITY_NOW} AS integrity, c.mode, c.level, c.rowid AS row, x.unsettled FROM unx_characters c ${RECOVERIES} WHERE c.account = ?`;
  const rows = hero ? sql.all(`${columns} AND c.rowid = ?`, account, hero.row) : sql.all(columns, account);
  return rows.map((c) => ({ integrity: unsettledBy(hero, c) ? c.integrity | 1 : c.integrity, mode: c.mode, level: c.level }));
}

// Why the lobby refuses to seat a player as the room's invader, or null; `characters` and hostCharacters() are those each
// side may be playing, and all of them have to allow it. Called inside room.join, which a Durable Object runs to the end
// before the next message: two invaders asking at once are seated one after the other.
export function invaderRefusal(characters, hostCharacters, room, members, isPublic) {
  if (!isPublic) return 'not_public';
  const description = readDescription(JSON.parse(room.bin_ext));
  if (!description) return 'invasion_unknown';
  if (!description.invasionAllowed) return 'invasion_disabled';
  if (description.invaders >= MAX_INVADERS || members.some((m) => m.role === INVADER)) return 'invader_present';
  if (!characters.length || !characters.every((c) => competitive(c.integrity))) return 'not_eligible';
  if (characters.some((c) => c.mode !== 'normal')) return 'not_normal';
  if (modeOf(JSON.parse(room.ints)) !== 'normal') return 'mode_mismatch';
  if (squadTooLarge(room, members)) return 'squad_size';
  if (HOST_LEVEL_BUILDS.has(room.build)) {
    const level = Math.max(...characters.map((c) => c.level));
    const gaps = new Set(hostCharacters().map((host) => level > host.level + 1));
    if (gaps.size !== 1) return 'host_unknown';
    if (gaps.has(true)) return 'level_gap';
  }
  return null;
}

// The role a room.join asks for: undefined is the cooperative join every client before this one sends.
export function requestedRole(role) {
  if (role === undefined || role === 'cooperative') return '';
  if (role === INVADER) return INVADER;
  return undefined;
}
