// Invasion (player versus player) as the game's own scripts define it (docs/ONLINE.md, Invasion): the host's room
// description says whether invasion is allowed and how many invaders the squad has, one invader at most, Normal mode
// only. The game's host still runs its own admission; this module keeps the lobby from seating an invader the host
// would refuse and from seating two invaders at once.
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
  'not_eligible'];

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
const modeOf = (ints) => (hardcore(ints) ? 'hardcore' : 'normal');

// What the launcher's room list shows: null when the room does not describe itself the way the game does.
export function invasionOf(room, members, isPublic) {
  const description = readDescription(JSON.parse(room.bin_ext));
  if (!description) return null;
  const invaders = Math.max(description.invaders, members.filter((m) => m.role === INVADER).length);
  const state = invaders > 0 ? 'active' : description.invasionAllowed ? 'allowed' : 'disabled';
  const invadable = state === 'allowed' && isPublic && members.length < room.slots;
  return { state, invadable };
}

// The character the account last signed in to UNX with, as the competitive services judge it.
function characterOf(sql, account) {
  const row = sql.get(`SELECT c.integrity AS integrity, c.mode AS mode FROM unx_players p
    JOIN unx_characters c ON c.account = p.account AND c.character = p.character WHERE p.account = ?`, account);
  return row ?? null;
}

// Why the lobby refuses to seat this account as the room's invader, or null. Called inside room.join, which a Durable
// Object runs to the end before the next message: two invaders asking at once are seated one after the other.
export function invaderRefusal(sql, account, room, members, isPublic) {
  if (!isPublic) return 'not_public';
  const description = readDescription(JSON.parse(room.bin_ext));
  if (!description) return 'invasion_unknown';
  if (!description.invasionAllowed) return 'invasion_disabled';
  if (description.invaders >= MAX_INVADERS || members.some((m) => m.role === INVADER)) return 'invader_present';
  const character = characterOf(sql, account);
  if (!character || !competitive(character.integrity)) return 'not_eligible';
  if (character.mode !== modeOf(JSON.parse(room.ints))) return 'mode_mismatch';
  return null;
}

// The role a room.join asks for: undefined is the cooperative join every client before this one sends.
export function requestedRole(role) {
  if (role === undefined || role === 'cooperative') return '';
  if (role === INVADER) return INVADER;
  return undefined;
}
