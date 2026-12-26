// The original UNX online-mission service (docs/UNX.md, Online missions): the host's game registers its squad with
// createOnlineMission, the Battles map asks for squads with startViewingOnlineMissions and the server pushes
// onlineMissionAvailable/Created/Updated/Deleted. Each record is one lobby room: identity, host, members, seats, visibility
// and invasion state are read from the room every time, and the stored part is only what the host's game sent.
import { INVADER, charactersOf, modeOf, readDescription } from './invasion.js';
import { SIGN_IN_AGAIN, wirePlayerId } from './unx.js';

export const ONLINE_MISSIONS_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS online_missions (id INTEGER PRIMARY KEY, room INTEGER NOT NULL UNIQUE, account TEXT NOT NULL,
     data TEXT NOT NULL, created INTEGER NOT NULL, updated INTEGER NOT NULL)`,
  // One row per viewing socket (a socket attachment is too small for the list it was sent): the world level it asked
  // for and a digest of each record it holds, so only real changes are sent.
  `CREATE TABLE IF NOT EXISTS online_mission_viewers (cid TEXT PRIMARY KEY, world INTEGER, fresh INTEGER NOT NULL,
     seen TEXT NOT NULL)`,
];

// The game's Data refuses a mission when more than 50 of the same base mission are listed ("too many online missions");
// 50 in all per viewer stays inside that.
export const MISSION_LIMITS = { listed: 50, dataChars: 6000 };
const WORLD_LEVEL_ATTR = 0x4f;

// Fields the server owns in a record; the host's copy of them is never stored. The game ages a mission that carries
// `lifetime` and refuses one marked `psn` while UNX is connected, so neither is part of a server record.
const SERVER_FIELDS = ['id', 'host_player_id', 'host_user_id', 'members', 'psn', 'lifetime'];
// What updateOnlineMission changes (the host sends these on each level change).
const UPDATE_FIELDS = ['current_level', 'level_phase', 'random_seed'];

const ok = (result) => (result === undefined ? { status: 'ok' } : { status: 'ok', result });
const refused = (note) => ({ status: 'bad_req', note });
const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const wholeNumber = (v) => (typeof v === 'number' && Number.isFinite(v) && v >= 0 && Math.trunc(v) === v ? v : null);

function digest(text) {
  let h = 0x811c9dc5;
  for (let i = 0; i < text.length; i++) h = Math.imul(h ^ text.charCodeAt(i), 0x01000193) >>> 0;
  return h;
}

// The host's Network_Manager admits an invader by help_call.invasion_allowed and rewrites the room description from it after
// every option change; createOnlineMission carried one copy of it and updateOnlineMission never carries it again.
export const invasionAllowed = (data, description) =>
  description ? description.invasionAllowed : data.invasion_allowed !== false;

function intAttr(ints, id) {
  const found = Array.isArray(ints) ? ints.find((a) => Array.isArray(a) && a[0] === id) : null;
  return found ? found[1] : null;
}

export class OnlineMissions {
  // lobby: the Lobby, for its rooms, members, sockets and friends
  constructor(lobby) {
    this.lobby = lobby;
    this.sql = lobby.host.sql;
    this.refreshLater = () => this.refresh();
    const live = new Set(lobby.host.sockets().map((c) => c.attachment()?.cid).filter(Boolean));
    for (const { cid } of this.sql.all('SELECT cid FROM online_mission_viewers')) {
      if (!live.has(cid)) this.forget(cid);
    }
  }

  // The socket closed: the game asks again after its next UNX login.
  forget(cid) {
    if (cid && this.sql.get('SELECT 1 AS x FROM online_mission_viewers WHERE cid = ?', cid)) {
      this.sql.run('DELETE FROM online_mission_viewers WHERE cid = ?', cid);
    }
  }

  handle(att, msg) {
    switch (msg.req) {
      case 'createOnlineMission': return this.create(att, msg.data);
      case 'updateOnlineMission': return this.update(att, msg.data);
      case 'joinOnlineMission': return this.join(att, msg.data);
      case 'leaveOnlineMission': return this.leave(att);
      case 'startViewingOnlineMissions': return this.startViewing(att, msg.data);
      case 'stopViewingOnlineMissions': return this.stopViewing(att);
      default: return refused('not an online-mission request');
    }
  }

  playerId(account) {
    return this.sql.get('SELECT player_id FROM unx_players WHERE account = ?', account)?.player_id ?? null;
  }

  ownRoom(att) {
    const room = att.room ? this.lobby.roomRow(att.room) : null;
    return room && room.owner === att.member ? room : null;
  }

  create(att, data) {
    if (!isObject(data)) return refused('createOnlineMission without data');
    const room = this.ownRoom(att);
    if (!room) return refused('createOnlineMission from a player who hosts no room');
    if (data.is_private === true) return refused('createOnlineMission for a private squad');
    if (typeof data.base_type !== 'string' || data.base_id === undefined || !isObject(data.metadata)) {
      return refused('createOnlineMission without base_type, base_id or metadata');
    }
    if (!this.playerId(att.account)) return refused('createOnlineMission before a UNX login');
    const kept = { ...data };
    for (const name of SERVER_FIELDS) delete kept[name];
    const text = JSON.stringify(kept);
    if (text.length > MISSION_LIMITS.dataChars) return refused('createOnlineMission data too large');
    const now = this.lobby.host.now();
    const id = Number(this.lobby.meta('online_mission_id') ?? 0) + 1;
    this.lobby.setMeta('online_mission_id', id);
    const replaced = this.sql.get('SELECT id FROM online_missions WHERE room = ?', room.id)?.id ?? null;
    this.sql.run('DELETE FROM online_missions WHERE room = ?', room.id);
    this.sql.run('INSERT INTO online_missions (id, room, account, data, created, updated) VALUES (?, ?, ?, ?, ?, ?)', id, room.id,
      att.account, text, now, now);
    this.changed();
    const replacing = replaced ? `, replacing ${replaced}` : '';
    return { ...ok({ id }), note: `online mission ${id} for room ${room.id} (${kept.base_type} ${kept.base_id}${replacing})` };
  }

  update(att, data) {
    const row = isObject(data) && Number.isInteger(data.id) ? this.sql.get('SELECT * FROM online_missions WHERE id = ?', data.id) : null;
    if (!row) return refused('updateOnlineMission for an unknown mission');
    if (row.account !== att.account || !this.ownRoom(att) || att.room !== row.room) return refused('updateOnlineMission from a player who is not its host');
    const stored = JSON.parse(row.data);
    for (const name of UPDATE_FIELDS) if (data[name] !== undefined) stored[name] = data[name];
    const text = JSON.stringify(stored);
    if (text.length > MISSION_LIMITS.dataChars) return refused('updateOnlineMission data too large');
    if (text !== row.data) {
      this.sql.run('UPDATE online_missions SET data = ?, updated = ? WHERE id = ?', text, this.lobby.host.now(), row.id);
      this.changed();
    }
    return { ...ok(), note: `online mission ${row.id} updated` };
  }

  // The game sends it after it entered the host's room; the room itself already knows the member.
  join(att, data) {
    const row = isObject(data) && Number.isInteger(data.id) ? this.sql.get('SELECT room FROM online_missions WHERE id = ?', data.id) : null;
    if (!row) return refused('joinOnlineMission for an unknown mission');
    const inside = att.room === row.room;
    return { ...ok(), note: `joined online mission ${data.id}${inside ? '' : ' (not in its room)'}` };
  }

  leave(att) {
    const room = this.ownRoom(att);
    const row = room ? this.sql.get('SELECT id FROM online_missions WHERE room = ? AND account = ?', room.id, att.account) : null;
    if (!row) return { ...ok(), note: 'left online mission' };
    this.sql.run('DELETE FROM online_missions WHERE id = ?', row.id);
    this.changed();
    return { ...ok(), note: `online mission ${row.id} ended by its host` };
  }

  // The game modes a viewer may be playing.
  modes(att) {
    return new Set(att.account ? charactersOf(this.sql, att.account, att.hero).map((c) => c.mode) : []);
  }

  startViewing(att, data) {
    if (this.modes(att).size > 1) return SIGN_IN_AGAIN;
    const world = isObject(data) ? wholeNumber(data.world_level) : null;
    // Asked again while viewing, the list the game already has is kept: only the differences follow.
    this.sql.run(`INSERT INTO online_mission_viewers (cid, world, fresh, seen) VALUES (?, ?, 1, '{}')
      ON CONFLICT(cid) DO UPDATE SET world = excluded.world`, att.cid, world);
    const listed = this.visibleFor(att, world).length;
    this.changed();
    return { ...ok(), note: `viewing online missions${world === null ? '' : ` of world level ${world}`}: ${listed} listed` };
  }

  stopViewing(att) {
    const row = this.sql.get('SELECT seen FROM online_mission_viewers WHERE cid = ?', att.cid);
    const had = row ? Object.keys(JSON.parse(row.seen)).length : 0;
    this.forget(att.cid);
    return { ...ok(), note: `stopped viewing online missions (${had} were listed)` };
  }

  // A room or mission changed: every viewer is brought up to date once the current answer has been sent.
  changed() {
    if (!this.lobby.deferred?.includes(this.refreshLater)) this.lobby.later(this.refreshLater);
  }

  // A room deleted with its last member, or whose host changed, ends its mission.
  roomGone(roomId) {
    this.sql.run('DELETE FROM online_missions WHERE room = ?', roomId);
    this.changed();
  }

  ownerChanged(roomId) {
    this.roomGone(roomId);
  }

  refresh() {
    for (const viewer of this.sql.all('SELECT * FROM online_mission_viewers')) {
      const s = this.lobby.socketByCid(viewer.cid);
      if (!s) {
        this.forget(viewer.cid);
        continue;
      }
      for (const event of this.diff(s.att, viewer)) this.lobby.send(s.conn, event);
    }
  }

  diff(att, viewer) {
    const seen = JSON.parse(viewer.seen);
    const first = viewer.fresh === 1;
    const now = {};
    const events = [];
    for (const record of this.visibleFor(att, viewer.world)) {
      const signature = digest(JSON.stringify(record));
      now[record.id] = signature;
      const before = seen[record.id];
      if (before === signature) continue;
      const event = before === undefined ? (first ? 'onlineMissionAvailable' : 'onlineMissionCreated') : 'onlineMissionUpdated';
      events.push({ ev: 'unx.event', event, data: record });
    }
    for (const id of Object.keys(seen)) {
      if (!(id in now)) events.push({ ev: 'unx.event', event: 'onlineMissionDeleted', data: { id: Number(id) } });
    }
    // An unchanged view costs no storage write: every room change refreshes every viewer.
    if (first || events.length) {
      this.sql.run('UPDATE online_mission_viewers SET fresh = 0, seen = ? WHERE cid = ?', JSON.stringify(now), viewer.cid);
    }
    return events;
  }

  // The records this viewer's Battles map may show, oldest first: what the game's own room search would find.
  visibleFor(att, world) {
    const [mode, other] = this.modes(att);
    if (!mode || other) return [];
    const out = [];
    for (const row of this.sql.all('SELECT * FROM online_missions ORDER BY id')) {
      const record = this.recordFor(att, mode, world, row);
      if (record) out.push(record);
      if (out.length >= MISSION_LIMITS.listed) break;
    }
    return out;
  }

  recordFor(att, mode, wanted, row) {
    const lobby = this.lobby;
    const room = lobby.roomRow(row.room);
    if (!room || room.game !== att.game || room.id === att.room || !lobby.isCompatible(att, room) || !lobby.isPublic(room)) return null;
    const members = lobby.memberRows(room.id);
    const owner = members.find((m) => m.member === room.owner);
    if (!owner || owner.account !== row.account || members.length >= room.slots) return null;
    const data = JSON.parse(row.data);
    const description = readDescription(JSON.parse(room.bin_ext));
    const friendsOnly = description ? description.friendsOnly : data.friends_only === true;
    if (data.is_private === true) return null;
    if (friendsOnly && owner.account !== att.account && !lobby.areFriends(att.account, owner.account)) return null;
    const ints = JSON.parse(room.ints);
    if (modeOf(ints) !== mode) return null;
    const world = intAttr(ints, WORLD_LEVEL_ATTR) ?? wholeNumber(data.world_level);
    if (wanted !== null && world !== wanted) return null;
    const hostId = this.playerId(owner.account);
    if (!hostId) return null;
    // The game seats the host from host_id and counts only the others as members (Enter needs fewer than three of them).
    const listed = [];
    for (const m of members) {
      if (m.member === room.owner) continue;
      const playerId = this.playerId(m.account);
      if (!playerId) continue;
      listed.push({ player_id: wirePlayerId(playerId), user_id: m.name, ...(m.role === INVADER && { is_invader: true }) });
    }
    const record = { ...data, id: row.id, host_player_id: wirePlayerId(hostId), host_user_id: owner.name, members: listed };
    record.invasion_allowed = invasionAllowed(data, description);
    if (description) record.friends_only = description.friendsOnly;
    return record;
  }
}
