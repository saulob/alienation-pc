// The lobby: accounts, friends, presence, rooms and the endpoint exchange (docs/ONLINE.md). Game traffic passes through
// it only as relay frames (relay.js). State lives in SQL tables and in each socket's attachment, so a hibernated
// Durable Object resumes as if it had never stopped; the same class runs in the local development server
// (local/server.js).
import { PROTECTION, RateLimiter } from './abuse.js';
import { ipGroup } from './edge.js';
import { DUMP_FRAME, INCIDENT, INCIDENT_LIMITED, IncidentDesk, isMinidump, sessionEndOf, readClaim, readClaims, readFeedback, readIncident } from './incidents.js';
import { CAPABILITIES, Relay } from './relay.js';
import { Unx, ONLINE_MISSION_REQUESTS, SIGN_IN_AGAIN, UNX_CAPABILITY, UNX_MIGRATION, PROFILE_MIGRATION } from './unx.js';
import { RECOVERY_MIGRATION } from './recovery.js';
import { OnlineMissions, ONLINE_MISSIONS_MIGRATION } from './online_missions.js';
import { LEAGUE_HISTORY_MIGRATION, RANKINGS_MIGRATION, RUNS_MIGRATION, resolvePolicy } from './rankings.js';
import { BOUNTIES_MIGRATION, BOUNTIES_CATALOGUE_MIGRATION } from './bounties.js';
import { INVADER, INVASION_CAPABILITY, charactersOf, invaderRefusal, invasionOf, readDescription, requestedRole } from './invasion.js';
import { DEFENDER_SIDE, INVADER_SIDE, INVASION_ENCOUNTER_MIGRATION, recordEncounter, repairEncounters,
  revokeEncounters,
  settleEncounterSides } from './encounters.js';
import { Metrics, countryCode, platformBit, platformCategory, sampleBucket, versionCategory, SAMPLE_MS } from './metrics.js';
import { sha256Hex, toHex } from './sha256.js';

export const PROTOCOL = 1;
// This service's own version, shown on the dashboard and in the hello answer; the protocol alone decides compatibility.
export const BACKEND_VERSION = '1.2.0';
// The only game this lobby serves; another game's client is refused at hello.
export const GAME = 'Alienation';
// A supported game build, "<title id>-<version>". Lockstep play needs the same executable, so only rooms of the same build
// ever meet.
const BUILD = /^CUSA\d{5}-\d{1,2}\.\d{2}$/;

export const LIMITS = {
  frameBytes: 32 * 1024,
  nameChars: 16,
  gameChars: 32,
  binAttrBytes: 0x100,
  binAttrsPerArray: 16,
  intAttrsPerRoom: 32,
  filters: 16,
  searchMax: 20,
  lanCandidates: 4,
  presenceDataBytes: 0x80,
  presenceStatusBytes: 0xc0,
  chatChars: 120,
  friends: 200,
  pendingOut: 50,
  pendingIn: 50,
  requestDays: 14,
  registrationsPerIpPerDay: 20,
  socketsPerIp: 16,
  heldEvents: 32,
  graceMs: 30000,
  // An unannounced invader admission given up later than this keeps what it recorded.
  cancelAdmissionMs: 20000,
  versionChars: 16,
  platformChars: 16,
  lobbyPlayers: 100,
  roomList: 50,
  // NP sessions (one per room) and invitations to them.
  sessionDataBytes: 16,
  sessionMaxUsers: 8,
  invitesPerSend: 16,
  invitesPending: 20,
  inviteMs: 30 * 60 * 1000,
  inviteMessageChars: 128,
  // Three missed keepalives (LobbyLink::Options::keepalive_ms) and a margin.
  lobbyStaleMs: 75000,
};

const BUCKETS = {
  any: { burst: 60, perSecond: 20 },
  room: { burst: 30, perSecond: 1 },
  chat: { burst: 5, perSecond: 1 },
};
// Each kind is shared by a socket (kept in its attachment, so hibernation does not refill it), an account (a reconnect
// does not refill it) and an address group (every account behind it).
const WRITE_BUDGETS = {
  state: { socket: 'wstate', account: 'stateWriteAccount', address: 'stateWriteAddress' },
  friend: { socket: 'wfriend', account: 'friendWriteAccount', address: 'friendWriteAddress' },
};
const UNKNOWN_OP = 'unknown op';
const ROOM_OPS = new Set(['room.create', 'room.join', 'room.leave', 'room.search', 'room.resume']);
// A receipt is the whole proof for these, so looking up a report never involves an account.
const NO_SESSION_OPS = new Set(['hello', 'incident.status', 'incident.read', 'incident.feedback', 'incident.dump', 'incident.dump_end']);
// Operations after which the live counts can have grown.
const GROWING_OPS = new Set(['hello', 'room.create', 'room.join', 'room.resume']);

export const FLAG_CLOSED = 0x40000000;
export const FLAG_FULL = 0x20000000;
export const FLAG_HIDDEN = 0x10000000;

const CODE_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
const DAY_MS = 24 * 3600 * 1000;
const MEMBER_IDS = [0x10, 0x20, 0x30, 0x40];
const FIRST_ROOM_ID = 4096;
// What net::online_name produces: the public list shows no text a real launcher could not have sent.
const LOBBY_NAME = /^[A-Za-z0-9_-]{1,16}$/;
const LOBBY_PLAYER = /^[0-9a-f]{32}$/;
const LOBBY_REV = /^[0-9a-f]{16}$/;
const LOBBY_VERSION = /^[0-9A-Za-z][0-9A-Za-z.+-]{0,15}$/;
const LOBBY_RANK = { incoming: 0, pending: 1, friend: 2, none: 3 };
const SESSION_ID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const INVITATION_ID = /^[0-9a-f]{32}$/;
const DEFAULT_NAME = 'Player';

export class LobbyError extends Error {
  constructor(code, detail = '', body = {}) {
    super(detail || code);
    this.code = code;
    this.body = body;
  }
}

const fail = (code, detail, body) => {
  throw new LobbyError(code, detail, body);
};

const SCHEMA = [
  `CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v TEXT NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS accounts (account TEXT PRIMARY KEY, secret_hash TEXT NOT NULL, code TEXT NOT NULL UNIQUE,
     name TEXT NOT NULL, created INTEGER NOT NULL, seen INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS friends (account TEXT NOT NULL, friend TEXT NOT NULL, since INTEGER NOT NULL,
     PRIMARY KEY (account, friend))`,
  `CREATE TABLE IF NOT EXISTS friend_requests (sender TEXT NOT NULL, target TEXT NOT NULL, ms INTEGER NOT NULL,
     PRIMARY KEY (sender, target))`,
  `CREATE TABLE IF NOT EXISTS registrations (ip TEXT NOT NULL, ms INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS rooms (id INTEGER PRIMARY KEY, game TEXT NOT NULL, world INTEGER NOT NULL,
     slots INTEGER NOT NULL, flags INTEGER NOT NULL, owner INTEGER NOT NULL, code TEXT NOT NULL UNIQUE,
     key TEXT NOT NULL, ints TEXT NOT NULL, bin_int TEXT NOT NULL, bin_ext TEXT NOT NULL, created INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS members (room INTEGER NOT NULL, member INTEGER NOT NULL, account TEXT NOT NULL,
     name TEXT NOT NULL, joined INTEGER NOT NULL, bin TEXT NOT NULL, conn TEXT, ip TEXT NOT NULL DEFAULT '',
     port INTEGER NOT NULL DEFAULT 0, lan TEXT NOT NULL DEFAULT '[]', grace_until INTEGER,
     held TEXT NOT NULL DEFAULT '[]', PRIMARY KEY (room, member))`,
  `CREATE TABLE IF NOT EXISTS room_sessions (id TEXT PRIMARY KEY, room INTEGER NOT NULL, owner TEXT NOT NULL,
     private INTEGER NOT NULL, max INTEGER NOT NULL, data TEXT NOT NULL, created INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS invitations (id TEXT PRIMARY KEY, session TEXT NOT NULL, sender TEXT NOT NULL,
     target TEXT NOT NULL, ms INTEGER NOT NULL, state TEXT NOT NULL)`,
];

// Applied once each, in order; meta 'schema' counts the ones done.
const MIGRATIONS = [
  [`ALTER TABLE rooms ADD COLUMN online_protocol INTEGER NOT NULL DEFAULT 0`,
    `ALTER TABLE members ADD COLUMN version TEXT NOT NULL DEFAULT ''`,
    `ALTER TABLE members ADD COLUMN platform TEXT NOT NULL DEFAULT ''`],
  [`ALTER TABLE accounts ADD COLUMN session INTEGER NOT NULL DEFAULT 0`],
  [`ALTER TABLE rooms ADD COLUMN peak_members INTEGER NOT NULL DEFAULT 0`,
    `ALTER TABLE rooms ADD COLUMN relayed INTEGER NOT NULL DEFAULT 0`],
  [`ALTER TABLE members ADD COLUMN public_ip TEXT NOT NULL DEFAULT ''`],
  [`ALTER TABLE rooms ADD COLUMN platforms INTEGER NOT NULL DEFAULT 0`],
  [`ALTER TABLE rooms ADD COLUMN build TEXT NOT NULL DEFAULT ''`],
  UNX_MIGRATION,
  RANKINGS_MIGRATION,
  RUNS_MIGRATION,
  PROFILE_MIGRATION,
  BOUNTIES_MIGRATION,
  BOUNTIES_CATALOGUE_MIGRATION,
  [], // step 13 is kept empty so the numbers of later steps stay as deployed
  [`ALTER TABLE members ADD COLUMN role TEXT NOT NULL DEFAULT ''`],
  INVASION_ENCOUNTER_MIGRATION,
  [repairEncounters],
  [settleEncounterSides],
  ONLINE_MISSIONS_MIGRATION,
  [`ALTER TABLE members ADD COLUMN admission TEXT NOT NULL DEFAULT ''`],
  [...RECOVERY_MIGRATION, ...LEAGUE_HISTORY_MIGRATION],
];

// {seq: the room.join, at, written: what it recorded while it can still be taken back, login: seatLogin}
const admissionOf = (member) => (member.admission ? JSON.parse(member.admission) : null);
// `held` is the connection that has the seat, or the end of its grace once lost: a Worker that keeps no logins changes
// either without it, and what it left behind no longer counts.
const withLogin = (hero, held) => (hero ? { login: { ...hero, held } } : {});
function seatLogin(member) {
  const login = admissionOf(member)?.login;
  return login && login.held === (member.conn ?? member.grace_until) ? { row: login.row, since: login.since, ...(login.unsettled && { unsettled: true }) } : undefined;
}
function heldBy(member, hero, held) {
  const { login, ...rest } = admissionOf(member) ?? {};
  const admission = { ...rest, ...withLogin(hero, held) };
  return Object.keys(admission).length ? JSON.stringify(admission) : '';
}

// ---- input validation ----
const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const isInt = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
const uint32 = (v) => (isInt(v, 0, 0xffffffff) ? v : fail('bad_request', 'uint32 expected'));

function decimalId(v) {
  if (typeof v !== 'string' || !/^[1-9][0-9]{0,19}$/.test(v) || BigInt(v) > 0xffffffffffffffffn) {
    fail('bad_request', 'id expected');
  }
  return v;
}

export function cleanText(v, maxChars) {
  if (typeof v !== 'string') fail('bad_request', 'text expected');
  // eslint-disable-next-line no-control-regex
  return Array.from(v.replace(/[\u0000-\u001f\u007f-\u009f]/g, '').trim()).slice(0, maxChars).join('');
}

function hexBytes(v, maxBytes) {
  if (typeof v !== 'string' || v.length % 2 || v.length > maxBytes * 2 || !/^[0-9a-fA-F]*$/.test(v)) {
    fail('bad_request', 'hex expected');
  }
  return v.toLowerCase();
}

// [[id, hex], ...]: binary attributes, merged by id.
function binAttrs(v) {
  if (v === undefined) return [];
  if (!Array.isArray(v) || v.length > LIMITS.binAttrsPerArray) fail('bad_request', 'attributes expected');
  return v.map((e) => {
    if (!Array.isArray(e) || e.length !== 2 || !isInt(e[0], 0, 0xffff)) fail('bad_request', 'attribute expected');
    return [e[0], hexBytes(e[1], LIMITS.binAttrBytes)];
  });
}

function intAttrs(v) {
  if (v === undefined) return [];
  if (!Array.isArray(v) || v.length > LIMITS.intAttrsPerRoom) fail('bad_request', 'attributes expected');
  return v.map((e) => {
    if (!Array.isArray(e) || e.length !== 2 || !isInt(e[0], 0, 0xffff)) fail('bad_request', 'attribute expected');
    return [e[0], uint32(e[1])];
  });
}

// The character's World Level, the game's searchable room attribute 0x4f (0 is World Level 1). A launcher before
// 0.3.0 published room world 1 for a World Level 1 host and still carried the level here; only that clamp is corrected.
const WORLD_LEVEL_ATTR = 0x4f;
function worldOf(ints, fallback) {
  const found = ints.find((e) => e[0] === WORLD_LEVEL_ATTR);
  return found && isInt(found[1], 0, 0xffff) ? found[1] : fallback;
}
function correctedWorld(ints, world) {
  return world === 1 && worldOf(ints, world) === 0 ? 0 : world;
}

function merge(old, changes, cap) {
  const byId = new Map(old);
  for (const [id, value] of changes) byId.set(id, value);
  if (byId.size > cap) fail('limit', 'too many attributes');
  return [...byId.entries()].sort((a, b) => a[0] - b[0]);
}

// The port version and platform a client reported, for players to read.
function clientOf(v) {
  return { version: v?.version ?? '', platform: v?.platform ?? '' };
}

// Players meet only with the same online protocol (a client that sent none has 0) and the same game build.
function compatible(att, room) {
  return (att.online_protocol ?? 0) === room.online_protocol && (att.build ?? '') === room.build;
}

function requireBuild(att) {
  if (!att.build) fail('bad_request', 'build');
}

// What a room search of the game finds: not closed or hidden.
function publicRoom(room) {
  return !(room.flags & (FLAG_CLOSED | FLAG_HIDDEN));
}

const IPV4 = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/;

export function ipv4Kind(ip) {
  const m = typeof ip === 'string' ? IPV4.exec(ip) : null;
  if (!m) return 'invalid';
  const o = m.slice(1).map(Number);
  if (o.some((x) => x > 255)) return 'invalid';
  if (o[0] === 127) return 'loopback';
  if (o[0] === 10 || (o[0] === 172 && o[1] >= 16 && o[1] < 32) || (o[0] === 192 && o[1] === 168)) return 'private';
  if (o[0] === 169 && o[1] === 254) return 'link';
  if (o[0] === 100 && o[1] >= 64 && o[1] < 128) return 'cgnat';
  if (o[0] === 0 || o[0] >= 224) return 'reserved';
  return 'public';
}

const isLocalAddress = (ip) => ip === '::1' || ipv4Kind(ip) === 'loopback';
const memberEndpoint = (att) => ({ ip: '', public_ip: '', port: 0, lan: [], ...att.udp });

export function formatFriendCode(code) {
  return `${code.slice(0, 4)}-${code.slice(4)}`;
}

export function normalizeFriendCode(text) {
  if (typeof text !== 'string') fail('bad_request', 'code expected');
  const code = text.toUpperCase().replace(/[\s-]/g, '');
  if (code.length !== 8 || [...code].some((c) => !CODE_ALPHABET.includes(c))) fail('bad_request', 'malformed code');
  return code;
}

function takeToken(bucket, spec, now) {
  const [tokens, last] = bucket ?? [spec.burst, now];
  const refilled = Math.min(spec.burst, tokens + ((now - last) / 1000) * spec.perSecond);
  if (refilled < 1) return null;
  return [refilled - 1, now];
}

export class Lobby {
  // host: { sql: { all(q, ...a), get(q, ...a), run(q, ...a), transaction(work) }, sockets(): Conn[], now(): ms, setAlarm(ms), log(text) }
  // Conn: { send(text), close(code, reason), attachment(), setAttachment(object), keepaliveAt(): ms }
  constructor(host, options = {}) {
    this.host = host;
    this.local = Boolean(options.local);
    for (const statement of SCHEMA) host.sql.run(statement);
    for (let done = Number(this.meta('schema') ?? 0); done < MIGRATIONS.length; done++) {
      host.sql.transaction(() => {
        for (const step of MIGRATIONS[done]) {
          if (typeof step === 'function') step(host.sql, host.now());
          else host.sql.run(step);
        }
        this.setMeta('schema', done + 1);
      });
    }
    if (!this.meta('salt')) this.setMeta('salt', this.randomHex(16));
    this.salt = this.meta('salt');
    this.metrics = new Metrics(host.sql, () => host.now());
    this.incidents = new IncidentDesk(host.sql, this.meta('salt'));
    this.alarmAt = options.alarmAt ?? null;
    this.unx = new Unx(host.sql, () => host.now(), resolvePolicy(options.rankingPolicy), (account) => this.seatedLogin(account));
    this.guards = {
      unxAccount: new RateLimiter(PROTECTION.unxAccount),
      scoreAccount: new RateLimiter(PROTECTION.scoreAccount),
      unxAddress: new RateLimiter(PROTECTION.unxAddress),
      hello: new RateLimiter(PROTECTION.hello),
      roomCreateAccount: new RateLimiter(PROTECTION.roomCreateAccount),
      roomCreateAddress: new RateLimiter(PROTECTION.roomCreateAddress),
      roomJoinAccount: new RateLimiter(PROTECTION.roomJoinAccount),
      publicEndpoint: new RateLimiter(PROTECTION.publicEndpoint),
      roomListAccount: new RateLimiter(PROTECTION.roomListAccount),
      roomListAddress: new RateLimiter(PROTECTION.roomListAddress),
      incidentAll: new RateLimiter(PROTECTION.incidentAll),
      incidentAccount: new RateLimiter(PROTECTION.incidentAccount),
      incidentAddress: new RateLimiter(PROTECTION.incidentAddress),
      incidentLookupAll: new RateLimiter(PROTECTION.incidentLookupAll),
      incidentStatusAddress: new RateLimiter(PROTECTION.incidentStatusAddress),
      incidentReadAddress: new RateLimiter(PROTECTION.incidentReadAddress),
      incidentDumpAddress: new RateLimiter(PROTECTION.incidentDumpAddress),
      incidentFeedbackAddress: new RateLimiter(PROTECTION.incidentFeedbackAddress),
      lobbyPublishAccount: new RateLimiter(PROTECTION.lobbyPublishAccount),
      lobbyListAccount: new RateLimiter(PROTECTION.lobbyListAccount),
      lobbyListAddress: new RateLimiter(PROTECTION.lobbyListAddress),
      lobbyRequestAccount: new RateLimiter(PROTECTION.lobbyRequestAccount),
      stateWriteAccount: new RateLimiter(PROTECTION.stateWriteAccount),
      stateWriteAddress: new RateLimiter(PROTECTION.stateWriteAddress),
      friendWriteAccount: new RateLimiter(PROTECTION.friendWriteAccount),
      friendWriteAddress: new RateLimiter(PROTECTION.friendWriteAddress),
      rejects: new RateLimiter({ burst: 1, perSecond: 1000 / PROTECTION.rejectWindowMs }),
    };
    this.relays = new Relay(this);
    this.missions = new OnlineMissions(this);
    this.reconcileSeats();
  }

  // Seats whose socket is gone (the object or the server restarted) get the usual grace instead of staying occupied.
  reconcileSeats() {
    const live = new Set(this.host.sockets().map((c) => c.attachment()?.cid).filter(Boolean));
    const until = this.host.now() + LIMITS.graceMs;
    for (const m of this.host.sql.all('SELECT room, member, conn, grace_until, admission FROM members WHERE conn IS NOT NULL')) {
      if (!live.has(m.conn)) this.holdSeat(m, seatLogin(m), until);
    }
    this.scheduleAlarm();
  }

  // A fresh development server has no sockets: rooms of the previous process are only ghosts.
  clearRooms() {
    const rooms = this.host.sql.get('SELECT COUNT(*) AS n FROM rooms').n;
    this.host.sql.run('DELETE FROM members');
    this.host.sql.run('DELETE FROM rooms');
    this.host.sql.run('DELETE FROM invitations');
    this.host.sql.run('DELETE FROM room_sessions');
    this.host.sql.run('DELETE FROM online_missions');
    this.host.sql.run('DELETE FROM online_mission_viewers');
    return rooms;
  }

  stats() {
    return {
      accounts: this.host.sql.get('SELECT COUNT(*) AS n FROM accounts').n,
      friendships: this.host.sql.get('SELECT COUNT(*) AS n FROM friends').n / 2,
      requests: this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests').n,
    };
  }

  registerAccount(account, hash, name, session = 0) {
    let code;
    do code = this.randomCode(8);
    while (this.host.sql.get('SELECT 1 AS x FROM accounts WHERE code = ?', code));
    const now = this.host.now();
    this.host.sql.run(`INSERT INTO accounts (account, secret_hash, code, name, created, seen, session)
      VALUES (?, ?, ?, ?, ?, ?, ?)`, account, hash, code, name, now, now, session ? now : 0);
    return this.accountRow(account);
  }

  // Development only (local/server.js --seed-friends): makes two identities friends, registering them if needed.
  seedFriends(a, b) {
    for (const id of [a, b]) {
      const hash = sha256Hex(id.secret);
      const row = this.accountRow(id.account);
      if (!row) this.registerAccount(id.account, hash, id.name);
      else if (row.secret_hash !== hash) fail('unauthorized', `account ${id.account} belongs to another secret`);
    }
    this.makeFriends(a.account, b.account);
  }

  // ---- connection lifecycle ----
  // Refuses a socket over the per-address limit; else returns its first attachment. `country` is the edge's, never the
  // client's.
  admit(ip, country = '') {
    const group = ipGroup(ip);
    if (!(this.local && isLocalAddress(ip))) {
      const open = this.host.sockets().filter((c) => ipGroup(c.attachment()?.ip) === group).length;
      if (open >= LIMITS.socketsPerIp) {
        this.diagnose('ws_upgrade_ip_cap');
        return null;
      }
    }
    this.diagnose('ws_upgrade_accepted');
    return { cid: this.randomHex(8), ip, opened: this.host.now(), country: countryCode(country) };
  }

  // Upgrades the Worker refused before they reached this object.
  edgeLimited(count) {
    if (count > 0) this.diagnose('ws_upgrade_limited', count);
  }

  message(conn, text) {
    const att = conn.attachment();
    if (!att || att.abusive) return;
    this.diagnose('ws_text_messages');
    if (!att.hello && !this.beforeHello(conn, att)) return;
    let seq = null;
    this.current = att;
    try {
      if (typeof text !== 'string') fail('bad_request', 'text frames only');
      if (text.length > INCIDENT.frameChars) fail('too_large');
      let msg;
      try {
        msg = JSON.parse(text);
      } catch {
        fail('bad_request', 'invalid JSON');
      }
      if (!isObject(msg) || typeof msg.op !== 'string' || !isInt(msg.seq, 0, 0x7fffffff)) fail('bad_request', 'envelope');
      seq = msg.seq;
      if (text.length > LIMITS.frameBytes && msg.op !== 'incident.file') fail('too_large');
      const now = this.host.now();
      const any = takeToken(att.ra, BUCKETS.any, now);
      if (!any) this.slowDown();
      att.ra = any;
      if (att.lobby) att.lobby.seen = now;
      // Leaving the held seat is free: a counted create or join took it, and a refused leave would keep it.
      const releases = msg.op === 'room.leave' && att.room > 0 && msg.room === String(att.room);
      if (ROOM_OPS.has(msg.op) && !releases) {
        const room = takeToken(att.rr, BUCKETS.room, now);
        if (!room) this.slowDown();
        att.rr = room;
      }
      if (!Object.hasOwn(HANDLERS, msg.op)) fail('bad_request', UNKNOWN_OP);
      if (!NO_SESSION_OPS.has(msg.op) && !att.hello) fail('no_session');
      this.index = null;
      this.failure = { op: msg.op, stage: '', committed: false };
      const body = HANDLERS[msg.op].call(this, att, msg, conn, text) ?? {};
      conn.setAttachment(att);
      conn.send(JSON.stringify({ re: seq, code: 'ok', ...body }));
      this.afterAnswer(msg.op);
      if (GROWING_OPS.has(msg.op)) this.observe();
    } catch (error) {
      this.deferred = null;
      const abusive = error instanceof LobbyError && this.strike(att, error, seq);
      conn.setAttachment(att);
      if (!(error instanceof LobbyError)) {
        this.logInternal(seq, error);
        conn.send(JSON.stringify({ re: seq, code: 'internal' }));
      } else {
        conn.send(JSON.stringify({ re: seq, code: error.code, ...error.body }));
      }
      if (abusive) this.closeAbusive(conn, att);
    } finally {
      this.current = null;
      this.index = null;
      this.failure = null;
    }
  }

  // Events after an answer already sent: a failure there is logged, never answered a second time.
  afterAnswer(op) {
    try {
      this.runDeferred();
    } catch (error) {
      this.deferred = null;
      this.failure = { ...this.failure, stage: `${this.failure?.stage || op} events` };
      this.logInternal(null, error);
    }
  }

  // What an internal failure was doing, for the Worker log: never the request, a token, an account or an address.
  logInternal(seq, error) {
    const f = this.failure ?? { op: '', stage: '', committed: false };
    const name = error?.name ?? typeof error;
    const message = String(error?.message ?? error).replace(/\s+/g, ' ').slice(0, 300);
    this.track(() => this.diagnose('internal_errors'));
    this.host.log(`lobby: internal error in ${f.op || 'request'} ${seq ?? '-'}: stage ${f.stage || 'handler'}, schema `
      + `${this.schemaText()}, ${f.committed ? 'stored before the failure' : 'nothing stored'}: ${name}: ${message}`);
    this.host.log(`lobby: internal error stack: ${error?.stack ?? error}`);
  }

  schemaText() {
    try {
      return `${this.meta('schema') ?? 'none'}/${MIGRATIONS.length}`;
    } catch {
      return 'unreadable';
    }
  }

  // Runs `work` as a named stage of the current request, for logInternal.
  stage(name, work) {
    if (this.failure) this.failure.stage = name;
    return work();
  }

  // One binary message: crash dump bytes of the report this socket announced, else a relay frame (relay.js).
  binary(conn, bytes) {
    if (bytes.length >= 2 && bytes[0] === DUMP_FRAME.magic[0] && bytes[1] === DUMP_FRAME.magic[1]) this.dumpFrame(conn, bytes);
    else this.relay(conn, bytes);
  }

  // One binary message: a relay frame, forwarded to a member of the sender's own room (relay.js).
  relay(conn, bytes) {
    this.relays.frame(conn, bytes);
  }

  // A dump chunk goes only where the socket's own `incident.dump` said it would: no report is named in the frame, so a
  // frame cannot reach another report. Anything else is a client that is not ours.
  dumpFrame(conn, bytes) {
    const att = conn.attachment();
    if (!att || att.abusive) return;
    const up = att.up;
    const payload = bytes.length - DUMP_FRAME.headerBytes;
    const valid = up && !up.refused && bytes[2] === DUMP_FRAME.version && bytes[3] === DUMP_FRAME.chunk && payload > 0
      && payload <= INCIDENT.dumpChunkBytes && up.at + payload <= up.total;
    if (!valid) {
      if (up?.refused) return;
      this.closeAbusive(conn, att);
      return;
    }
    const data = bytes.subarray(DUMP_FRAME.headerBytes);
    if (up.at === 0 && !isMinidump(data)) {
      up.refused = 'not_minidump';
    } else {
      try {
        if (this.incidents.appendDump(up.ticket, up.at, data)) up.at += payload;
        else up.refused = 'closed';
      } catch {
        att.up = null;
        this.closeAbusive(conn, att);
        return;
      }
    }
    conn.setAttachment(att);
  }

  slowDown() {
    this.diagnose('ws_control_limited');
    fail('limit', 'slow down');
  }

  // A refused or malformed request costs its sender nothing, so a socket that keeps producing them loses its connection.
  // True when this one was the last it gets.
  strike(att, error, seq) {
    const counted = error.code === 'limit' || error.code === 'too_large' || seq === null || error.message === UNKNOWN_OP;
    if (!counted) return false;
    const left = takeToken(att.strikes, PROTECTION.refusedRequests, this.host.now());
    if (left) att.strikes = left;
    return !left;
  }

  // Counted in the attachment, so a socket that never signs in cannot outlast the limit through hibernation.
  beforeHello(conn, att) {
    att.early = (att.early ?? 0) + 1;
    if (att.early > PROTECTION.preHelloFrames) {
      this.closeAbusive(conn, att, 'ws_preauth_closed', 'sign in first');
      return false;
    }
    conn.setAttachment(att);
    return true;
  }

  // Nothing the socket sends afterwards is handled, even what the runtime still delivers.
  closeAbusive(conn, att, diagnostic = 'lobby_abuse_closed', reason = 'too many refused requests') {
    att.abusive = true;
    conn.setAttachment(att);
    this.diagnose(diagnostic);
    try {
      conn.close(1008, reason);
    } catch {
      // Already closing.
    }
  }

  // Work queued while handling a message runs after its answer went out (events follow the response).
  runDeferred() {
    while (this.deferred?.length) {
      const batch = this.deferred;
      this.deferred = null;
      for (const fn of batch) fn();
    }
  }

  // A socket closed: a seat is held for the grace period; presence ends with the account's last present socket.
  closed(conn) {
    const att = conn.attachment();
    if (att) this.relays.forgetConnection(att.cid);
    if (att) this.missions.forget(att.cid);
    if (!att?.hello) return;
    this.index = null;
    if (att.room) {
      const member = this.memberRow(att.room, att.member);
      if (member && member.conn === att.cid) {
        this.holdSeat(member, att.hero, this.host.now() + LIMITS.graceMs);
        this.scheduleAlarm();
      }
    }
    if (att.presence && !this.presentSockets(att.account, att.cid).length) {
      this.notifyFriends(att.account, { ev: 'friend.offline', account: att.account });
    }
    att.room = 0;
    att.hello = false;
    conn.setAttachment(att);
    this.runDeferred();
    this.index = null;
  }

  alarm() {
    this.index = null;
    this.alarmAt = null;
    const now = this.host.now();
    for (const m of this.host.sql.all('SELECT room, member FROM members WHERE grace_until IS NOT NULL AND grace_until <= ?', now)) {
      this.removeMember(m.room, m.member, 'disconnect');
    }
    this.runDeferred();
    this.index = null;
    this.track(() => this.metrics.flushDiagnostics());
    this.observe();
  }

  // The next seat grace to end, and while anyone is connected the next usage sample.
  scheduleAlarm() {
    const grace = this.host.sql.get('SELECT MIN(grace_until) AS t FROM members WHERE grace_until IS NOT NULL')?.t ?? null;
    const sample = this.sockets().length || this.metrics.waiting() ? sampleBucket(this.host.now()) + SAMPLE_MS : null;
    const at = grace && sample ? Math.min(grace, sample) : grace ?? sample;
    if (at && at !== this.alarmAt) {
      this.alarmAt = at;
      this.host.setAlarm(at);
    }
  }

  // ---- metrics ----
  // What is online now, from the open sockets and the room tables: a player with several connections counts once.
  liveMetrics() {
    this.index = null;
    const players = new Map();
    for (const { att } of this.sockets()) if (att.presence && !players.has(att.account)) players.set(att.account, att);
    const tally = (pick) => {
      const counts = new Map();
      for (const att of players.values()) counts.set(pick(att), (counts.get(pick(att)) ?? 0) + 1);
      return counts;
    };
    const rooms = this.host.sql.all(`SELECT r.slots, r.flags, r.build, COUNT(m.member) AS members FROM rooms r
      LEFT JOIN members m ON m.room = r.id GROUP BY r.id`);
    const roomTally = (pick) => {
      const counts = new Map();
      for (const room of rooms) counts.set(pick(room), (counts.get(pick(room)) ?? 0) + 1);
      return counts;
    };
    return {
      online: players.size,
      in_rooms: this.host.sql.get('SELECT COUNT(DISTINCT account) AS n FROM members WHERE conn IS NOT NULL').n,
      rooms: rooms.length,
      joinable_rooms: rooms.filter((r) => publicRoom(r) && r.members > 0 && r.members < r.slots).length,
      room_players: roomTally((r) => `${r.members}/${r.slots}`),
      room_build: roomTally((r) => (BUILD.test(r.build ?? '') ? r.build : 'None')),
      platform: tally((att) => platformCategory(att.platform)),
      version: tally((att) => versionCategory(att.version)),
      country: tally((att) => countryCode(att.country)),
      protocol: tally((att) => String(att.online_protocol ?? 0)),
      build: tally((att) => (BUILD.test(att.build ?? '') ? att.build : 'None')),
      relay_capable: [...players.values()].filter((att) => att.relay).length,
    };
  }

  // Metrics never fail a lobby operation.
  track(fn) {
    try {
      fn();
    } catch (error) {
      this.host.log(`lobby: metrics error: ${error?.stack ?? error}`);
    }
  }

  diagnose(name, amount = 1) {
    if (!this.metrics.diagnose(name, amount)) return;
    this.scheduleAlarm();
    this.index = null;
  }

  // Counted in memory and written with the diagnostics, so neither a refused join nor a relayed frame costs a write.
  tally(dimension, value, amount = 1) {
    if (!this.metrics.tally(dimension, value, amount)) return;
    this.scheduleAlarm();
    this.index = null;
  }

  joinFailed(code, body = {}) {
    this.tally('join_failed', code);
    fail(code, '', body);
  }

  // One rejection per reason and key per window: a reconnect loop must not write on every turn.
  countReject(reason, key) {
    if (this.guards.rejects.take(`${reason}|${key}`, this.host.now())) this.track(() => this.metrics.reject(reason));
  }

  markRelayed(roomId) {
    this.track(() => this.host.sql.run('UPDATE rooms SET relayed = 1 WHERE id = ? AND relayed = 0', roomId));
  }

  exempt(att) {
    return this.local && isLocalAddress(att.ip);
  }

  observe() {
    this.track(() => this.metrics.observe(this.liveMetrics()));
    this.scheduleAlarm();
  }

  metricsSummary() {
    return { ...this.metrics.summary(this.liveMetrics()), backend: BACKEND_VERSION, proto: PROTOCOL, rankings: { ...this.unx.rankings.summary(), assignments: this.unx.bounties.summary() } };
  }

  metricsHistory(days) {
    return this.metrics.history(days);
  }

  // ---- helpers ----
  meta(key) {
    return this.host.sql.get('SELECT v FROM meta WHERE k = ?', key)?.v ?? null;
  }

  setMeta(key, value) {
    this.host.sql.run('INSERT INTO meta (k, v) VALUES (?, ?) ON CONFLICT(k) DO UPDATE SET v = excluded.v', key, String(value));
  }

  randomHex(bytes) {
    return toHex(crypto.getRandomValues(new Uint8Array(bytes)));
  }

  randomCode(length) {
    const values = crypto.getRandomValues(new Uint8Array(length));
    return Array.from(values, (v) => CODE_ALPHABET[v % CODE_ALPHABET.length]).join('');
  }

  ipKey(ip) {
    return sha256Hex(`${this.meta('salt')}|${ipGroup(ip)}`).slice(0, 32);
  }

  // Greeted sockets; the one whose message is being handled carries its live attachment, not a stored copy.
  sockets() {
    if (!this.index) {
      this.index = [];
      for (const conn of this.host.sockets()) {
        const stored = conn.attachment();
        const att = stored && this.current && stored.cid === this.current.cid ? this.current : stored;
        if (att?.hello) this.index.push({ conn, att });
      }
    }
    return this.index;
  }

  socketByCid(cid) {
    return cid ? this.sockets().find((s) => s.att.cid === cid) ?? null : null;
  }

  presentSockets(account, exceptCid = null) {
    return this.sockets().filter((s) => s.att.account === account && s.att.presence && s.att.cid !== exceptCid);
  }

  send(conn, event) {
    try {
      conn.send(JSON.stringify(event));
    } catch {
      // A socket that is closing; its close handler runs next.
    }
  }

  later(fn) {
    (this.deferred ??= []).push(fn);
  }

  // ---- rooms ----
  isCompatible(att, room) {
    return compatible(att, room);
  }

  isPublic(room) {
    return publicRoom(room);
  }

  roomRow(id) {
    return this.host.sql.get('SELECT * FROM rooms WHERE id = ?', id) ?? null;
  }

  memberRows(room) {
    return this.host.sql.all('SELECT * FROM members WHERE room = ? ORDER BY member', room);
  }

  memberRow(room, member) {
    return this.host.sql.get('SELECT * FROM members WHERE room = ? AND member = ?', room, member) ?? null;
  }

  roomFlags(room, count) {
    return (count >= room.slots ? room.flags | FLAG_FULL : room.flags & ~FLAG_FULL) >>> 0;
  }

  memberView(m) {
    return { id: m.member, account: m.account, name: m.name, joined: m.joined, bin: JSON.parse(m.bin), ...clientOf(m) };
  }

  fullRoom(room) {
    const members = this.memberRows(room.id);
    return {
      id: String(room.id), world: room.world, slots: room.slots, flags: this.roomFlags(room, members.length),
      owner: room.owner, code: room.code, key: room.key, members: members.map((m) => this.memberView(m)),
      ints: JSON.parse(room.ints), bin_int: JSON.parse(room.bin_int), bin_ext: JSON.parse(room.bin_ext),
      online_protocol: room.online_protocol, build: room.build,
    };
  }

  briefRoom(room, members) {
    const owner = members.find((m) => m.member === room.owner) ?? members[0];
    return {
      id: String(room.id), world: room.world, slots: room.slots, count: members.length,
      flags: this.roomFlags(room, members.length), code: room.code, owner_account: owner?.account ?? '0',
      owner_name: owner?.name ?? '', ints: JSON.parse(room.ints), bin_ext: JSON.parse(room.bin_ext),
      online_protocol: room.online_protocol, build: room.build, ...clientOf(owner),
    };
  }

  // Sends to every member of a room; members in their grace period get it later (at most heldEvents, else their seat
  // ends now).
  toRoom(roomId, event, exceptMember = 0, hold = true) {
    for (const m of this.memberRows(roomId)) {
      if (m.member === exceptMember) continue;
      if (m.conn) {
        const s = this.socketByCid(m.conn);
        if (s) this.send(s.conn, event);
      } else if (hold && m.grace_until !== null) {
        const held = JSON.parse(m.held);
        if (held.length >= LIMITS.heldEvents) {
          this.later(() => this.removeMember(roomId, m.member, 'disconnect'));
          continue;
        }
        held.push(event);
        this.host.sql.run('UPDATE members SET held = ? WHERE room = ? AND member = ?', JSON.stringify(held), roomId, m.member);
      }
    }
  }

  // The endpoint of `about` as `to` may use it. `ip` is the observed address, which alone decides who gets LAN candidates;
  // `public_ip` is unverified, so it is only ever something to dial.
  peerEvent(roomId, about, to) {
    const event = { ev: 'peer', room: String(roomId), member: about.member, account: about.account,
      ip: about.public_ip || about.ip, port: about.port };
    if (about.ip && about.ip === to.ip) event.lan = JSON.parse(about.lan);
    return event;
  }

  sendPeer(roomId, about, to) {
    if (!about.port || !to.conn) return;
    const s = this.socketByCid(to.conn);
    if (s) this.send(s.conn, this.peerEvent(roomId, about, to));
  }

  holdSeat(member, hero, until) {
    this.host.sql.run('UPDATE members SET conn = NULL, grace_until = ?, admission = ? WHERE room = ? AND member = ?', until,
      heldBy(member, hero, until), member.room, member.member);
  }

  // The connection signed in, perhaps with another character, while it has a seat.
  keepLogin(att) {
    const member = att.room ? this.memberRow(att.room, att.member) : null;
    if (!member || member.conn !== att.cid) return;
    const admission = heldBy(member, att.hero, att.cid);
    if (admission !== member.admission) {
      this.host.sql.run('UPDATE members SET admission = ? WHERE room = ? AND member = ?', admission, att.room, att.member);
    }
  }

  saveAdmission(roomId, memberId, admission) {
    this.host.sql.run('UPDATE members SET admission = ? WHERE room = ? AND member = ?', JSON.stringify(admission), roomId, memberId);
  }

  // The squad's own game counts an invader only after letting it in: nothing recorded for it is taken back from then on.
  establishInvasion(roomId) {
    for (const member of this.memberRows(roomId)) {
      const admission = admissionOf(member);
      if (admission?.written) this.saveAdmission(roomId, member.member, { seq: admission.seq, login: admission.login });
    }
  }

  invaderRefusal(att, room, members) {
    const owner = members.find((m) => m.member === room.owner) ?? members[0];
    const host = () => (owner ? charactersOf(this.host.sql, owner.account, seatLogin(owner)) : []);
    return invaderRefusal(charactersOf(this.host.sql, att.account, att.hero), host, room, members, publicRoom(room));
  }

  // The login of the account's seat; undefined when none or several characters have one.
  seatedLogin(account) {
    const seats = this.host.sql.all('SELECT conn, grace_until, admission FROM members WHERE account = ?', account);
    const logins = new Map(seats.map(seatLogin).filter(Boolean).map((login) => [login.row, login]));
    return logins.size === 1 ? [...logins.values()][0] : undefined;
  }

  // An invader given up before that leaves no board open: its own, the squad's, or a player's seated beside it.
  forfeitAdmission(roomId, seat, lostAt) {
    const own = seat.role === INVADER ? admissionOf(seat) : null;
    if (!own?.written || lostAt - own.at > LIMITS.cancelAdmissionMs) return;
    const admissions = this.memberRows(roomId).map(admissionOf).filter((a) => a?.written && a.at >= own.at);
    this.host.sql.transaction(() => {
      for (const { at, written } of admissions.sort((a, b) => b.at - a.at)) revokeEncounters(this.host.sql, at, written);
    });
  }

  // The socket may still look open: it loses its seat before another connection acts on it.
  unseat(found) {
    this.relays.forgetConnection(found.att.cid);
    found.att.room = 0;
    found.conn.setAttachment(found.att);
    try {
      found.conn.close(4001, 'seat taken by a new connection');
    } catch {
      // Already closing.
    }
  }

  // The sender never received the answer to its invader join, so it can neither resume nor otherwise leave that seat.
  releaseAbandoned(att, msg) {
    const roomId = Number(decimalId(msg.room));
    const seat = this.memberRows(roomId).find((m) => m.account === att.account && m.role === INVADER && m.conn !== att.cid
      && admissionOf(m)?.seq === msg.abandoned);
    if (!seat) return {};
    // Only its successor knows that join, as in room.resume.
    att.hero ??= seatLogin(seat);
    const old = this.socketByCid(seat.conn);
    if (old) this.unseat(old);
    this.removeMember(roomId, seat.member, 'disconnect');
    this.tally('activity', 'room_leaves');
    return {};
  }

  removeMember(roomId, memberId, why) {
    const room = this.roomRow(roomId);
    const member = room && this.memberRow(roomId, memberId);
    if (!member) return;
    if (why === 'disconnect') {
      const lostAt = member.grace_until === null ? this.host.now() : member.grace_until - LIMITS.graceMs;
      this.forfeitAdmission(roomId, member, lostAt);
    }
    this.host.sql.run('DELETE FROM members WHERE room = ? AND member = ?', roomId, memberId);
    this.relays.forgetMember(roomId, memberId);
    const rest = this.memberRows(roomId);
    if (!rest.length) {
      this.track(() => this.metrics.roomClosed({ peak: room.peak_members, lifetimeMs: this.host.now() - room.created,
        relayed: room.relayed === 1, platforms: room.platforms }));
      this.host.sql.run('DELETE FROM rooms WHERE id = ?', roomId);
      this.dropSessions(roomId);
      this.relays.forgetRoom(roomId);
      this.missions.roomGone(roomId);
      return;
    }
    const id = String(roomId);
    if (room.owner === memberId) {
      const next = (rest.find((m) => m.conn) ?? rest[0]).member;
      this.host.sql.run('UPDATE rooms SET owner = ? WHERE id = ?', next, roomId);
      this.toRoom(roomId, { ev: 'room.owner', room: id, from: memberId, to: next });
      this.missions.ownerChanged(roomId);
    } else {
      this.missions.changed();
    }
    this.toRoom(roomId, { ev: 'peer.gone', room: id, member: memberId });
    this.toRoom(roomId, { ev: 'room.member_left', room: id, member: memberId, why });
  }

  requireRoom(att, roomText) {
    const roomId = Number(decimalId(roomText));
    if (att.room !== roomId) fail('not_found', 'not in that room');
    const room = this.roomRow(roomId);
    if (!room) fail('not_found');
    return room;
  }

  // A room this client may read: its own, or one of its build that a search could find.
  visibleRoom(att, roomId) {
    const room = this.roomRow(roomId);
    if (!room || room.game !== att.game) return null;
    if (att.room === room.id) return room;
    return compatible(att, room) && publicRoom(room) ? room : null;
  }

  requireOwner(att, room) {
    if (room.owner !== att.member) fail('not_owner');
  }

  insertMember(att, roomId, memberId, bin, role = '') {
    const udp = memberEndpoint(att);
    this.host.sql.run(`INSERT INTO members (room, member, account, name, joined, bin, conn, ip, public_ip, port, lan, version,
      platform, role, admission) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, roomId, memberId, att.account, att.name, this.host.now(),
      JSON.stringify(bin), att.cid, udp.ip, udp.public_ip, udp.port, JSON.stringify(udp.lan), att.version ?? '', att.platform ?? '',
      role, heldBy({}, att.hero, att.cid));
  }

  exchangeEndpoints(roomId, joinerId) {
    const rows = this.memberRows(roomId);
    const joiner = rows.find((m) => m.member === joinerId);
    // A seat can be taken before its first report, and its socket always knows the observed address the LAN rule needs.
    const receiver = { ...joiner, ip: this.socketByCid(joiner.conn)?.att.ip ?? joiner.ip };
    for (const other of rows) {
      if (other.member === joinerId) continue;
      this.sendPeer(roomId, other, receiver);
      this.sendPeer(roomId, joiner, other);
    }
  }

  // ---- NP sessions and invitations ----
  // The game makes one session per room (POST /v1/sessions) right after creating it; joiners reach the room through it.
  roomSession(roomId) {
    return this.host.sql.get('SELECT * FROM room_sessions WHERE room = ? ORDER BY created DESC LIMIT 1', roomId) ?? null;
  }

  sessionRow(text) {
    if (typeof text !== 'string' || !SESSION_ID.test(text)) fail('bad_request', 'session');
    return this.host.sql.get('SELECT * FROM room_sessions WHERE id = ?', text) ?? null;
  }

  // A private session (friends-only or invite-only squad) is open to the players invited to it and to the owner's
  // friends; the game's host still applies its own friends-only and invite-only checks to whoever joins.
  mayJoinPrivate(account, session) {
    if (session.owner === account || this.areFriends(account, session.owner)) return true;
    return Boolean(this.host.sql.get(`SELECT 1 AS x FROM invitations WHERE session = ? AND target = ? AND state != 'declined'
      AND ms >= ?`, session.id, account, this.host.now() - LIMITS.inviteMs));
  }

  // The room behind a session, as this client may enter it; fails with the reason the game's join reports.
  sessionRoom(att, text) {
    const session = this.sessionRow(text);
    const room = session && this.roomRow(session.room);
    if (!session || !room || room.game !== att.game || room.flags & FLAG_CLOSED) fail('not_found');
    if (!compatible(att, room)) fail('incompatible', '', { build: room.build, online_protocol: room.online_protocol });
    if (session.private && !this.mayJoinPrivate(att.account, session)) fail('forbidden');
    return { session, room };
  }

  dropSessions(roomId) {
    for (const { id } of this.host.sql.all('SELECT id FROM room_sessions WHERE room = ?', roomId)) {
      this.host.sql.run('DELETE FROM invitations WHERE session = ?', id);
    }
    this.host.sql.run('DELETE FROM room_sessions WHERE room = ?', roomId);
  }

  newSessionId() {
    const hex = this.randomHex(16);
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
  }

  // An invitation as its target sees it: who sent it, to which build, whether that room can still take a player.
  invitationView(row, viewer) {
    const session = this.host.sql.get('SELECT * FROM room_sessions WHERE id = ?', row.session);
    const room = session && this.roomRow(session.room);
    const sender = this.accountRow(row.sender);
    const count = room ? this.memberRows(room.id).length : 0;
    return { invitation: row.id, session: row.session, account: row.sender, name: sender?.name ?? '',
      ...this.shownAs(row.sender, sender?.name ?? ''), build: room?.build ?? '', players: count, slots: room?.slots ?? 0,
      minutes: Math.floor((this.host.now() - row.ms) / 60000),
      joinable: Boolean(room && viewer.build && compatible(viewer, room) && count < room.slots && !(room.flags & FLAG_CLOSED)) };
  }

  expireInvitations() {
    this.host.sql.run('DELETE FROM invitations WHERE ms < ?', this.host.now() - LIMITS.inviteMs);
  }

  // ---- friends ----
  accountRow(account) {
    return this.host.sql.get('SELECT * FROM accounts WHERE account = ?', account) ?? null;
  }

  areFriends(a, b) {
    return Boolean(this.host.sql.get('SELECT 1 AS x FROM friends WHERE account = ? AND friend = ?', a, b));
  }

  friendCount(account) {
    return this.host.sql.get('SELECT COUNT(*) AS n FROM friends WHERE account = ?', account).n;
  }

  // `viewer` is the reading session: a room is joinable only for a viewer of the same build and protocol.
  friendView(account, viewer) {
    const viewerGame = viewer.game;
    const row = this.accountRow(account);
    const view = { account, name: row?.name ?? '', online: false, ...this.shownAs(account, row?.name) };
    const present = this.presentSockets(account);
    if (!present.length) return view;
    view.online = true;
    const inRoom = present.find((s) => s.att.room) ?? present[0];
    view.game = inRoom.att.game;
    Object.assign(view, { online_protocol: inRoom.att.online_protocol ?? 0, build: inRoom.att.build ?? '' }, clientOf(inRoom.att));
    if (inRoom.att.room && inRoom.att.game === viewerGame) {
      const room = this.roomRow(inRoom.att.room);
      if (room) {
        view.room = String(room.id);
        view.code = room.code;
        const count = this.memberRows(room.id).length;
        const open = Boolean(viewer.build) && compatible(viewer, room) && count < room.slots && !(room.flags & FLAG_CLOSED);
        view.joinable = open && publicRoom(room);
        const session = this.roomSession(room.id);
        if (open && session && (!session.private || this.mayJoinPrivate(viewer.account, session))) {
          view.session = session.id;
          view.joinable = true;
        }
      }
    }
    const withData = present.find((s) => s.att.pdata) ?? null;
    if (withData && withData.att.game === viewerGame) {
      view.data = withData.att.pdata;
      if (withData.att.pstatus) view.status = withData.att.pstatus;
    }
    return view;
  }

  friendsOf(account) {
    return this.host.sql.all('SELECT friend FROM friends WHERE account = ? ORDER BY friend', account).map((r) => r.friend);
  }

  notifyAccount(account, event) {
    for (const s of this.sockets()) if (s.att.account === account) this.send(s.conn, event);
  }

  notifyFriends(account, event) {
    for (const friend of this.friendsOf(account)) this.notifyAccount(friend, event);
  }

  expireRequests() {
    this.host.sql.run('DELETE FROM friend_requests WHERE ms < ?', this.host.now() - LIMITS.requestDays * DAY_MS);
  }

  makeFriends(a, b) {
    const now = this.host.now();
    this.host.sql.run('INSERT OR IGNORE INTO friends (account, friend, since) VALUES (?, ?, ?)', a, b, now);
    this.host.sql.run('INSERT OR IGNORE INTO friends (account, friend, since) VALUES (?, ?, ?)', b, a, now);
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', a, b, b, a);
    this.tally('activity', 'friendships');
    this.missions.changed();
  }

  // Counted after the secret matched, so nobody can lock out another account by guessing at it.
  limitHello(att, account, now) {
    if (this.exempt(att) || this.guards.hello.take(account, now)) return;
    this.diagnose('hello_limited');
    fail('limit', 'too many sign-ins');
  }

  // A reconnect rewrites the account only when something changed or the last write is old.
  touchAccount(row, name, now, newSession) {
    if (newSession) {
      this.host.sql.run('UPDATE accounts SET name = ?, seen = ?, session = ? WHERE account = ?', name, now, now, row.account);
    } else if (row.name !== name || now - row.seen >= PROTECTION.seenRefreshMs) {
      this.host.sql.run('UPDATE accounts SET name = ?, seen = ? WHERE account = ?', name, now, row.account);
    }
  }

  limitRoomCreate(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { roomCreateAccount, roomCreateAddress } = this.guards;
    if (!roomCreateAccount.allows(att.account, now) || !roomCreateAddress.allows(address, now)) {
      this.diagnose('room_create_limited');
      fail('limit', 'creating rooms too fast');
    }
    roomCreateAccount.take(att.account, now);
    roomCreateAddress.take(address, now);
  }

  limitRoomJoin(att) {
    if (this.exempt(att) || this.guards.roomJoinAccount.take(att.account, this.host.now())) return;
    this.diagnose('room_join_limited');
    fail('limit', 'joining rooms too fast');
  }

  // Spent only by a request about to change a stored row, once it is valid: the game repeats most of its updates, and those
  // write nothing. A refusal spends nothing and writes nothing.
  limitWrite(att, kind) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const budget = WRITE_BUDGETS[kind];
    const spec = PROTECTION[budget.account];
    const account = this.guards[budget.account];
    const address = this.guards[budget.address];
    const group = ipGroup(att.ip);
    const socket = takeToken(att[budget.socket], spec, now);
    if (!socket || !account.allows(att.account, now) || !address.allows(group, now)) {
      this.diagnose('write_limited');
      fail('limit', 'writing too fast', { retry_ms: Math.ceil(1000 / spec.perSecond) });
    }
    att[budget.socket] = socket;
    account.take(att.account, now);
    address.take(group, now);
  }

  claimedIp(att, msg) {
    return att.ip.includes(':') && ipv4Kind(msg.public_ip) === 'public' ? msg.public_ip : '';
  }

  // Peers send UDP toward a client's advertised IPv4 and nothing can verify it, so each new endpoint spends budget of the
  // observed address. Past that budget the client has no public IPv4 and its peers use the relay.
  advertisedIp(att, msg, lan) {
    if (!this.claimedIp(att, msg)) return '';
    const last = att.udp;
    if (last?.public_ip === msg.public_ip && last.port === msg.port && JSON.stringify(last.lan) === JSON.stringify(lan)) {
      return msg.public_ip;
    }
    if (this.exempt(att) || this.guards.publicEndpoint.take(ipGroup(att.ip), this.host.now())) return msg.public_ip;
    this.diagnose('public_endpoint_limited');
    return '';
  }

  // The launcher's room list reads tables only; its budget is its own, so it never costs a room.search token of the game.
  limitRoomList(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { roomListAccount, roomListAddress } = this.guards;
    if (!roomListAccount.allows(att.account, now) || !roomListAddress.allows(address, now)) {
      this.diagnose('room_list_limited');
      fail('limit', 'listing rooms too fast');
    }
    roomListAccount.take(att.account, now);
    roomListAddress.take(address, now);
  }

  // In memory, so a flood of refused attempts costs no SQL; the quota is counted in SQL because it has to outlive the
  // object's hibernation.
  limitIncidentAttempt(att) {
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { incidentAll, incidentAccount, incidentAddress } = this.guards;
    if (!incidentAll.allows('all', now) || !incidentAccount.allows(att.account, now) || !incidentAddress.allows(address, now)) {
      this.diagnose('incident_limited');
      fail('limit', 'too many report attempts');
    }
    incidentAll.take('all', now);
    incidentAccount.take(att.account, now);
    incidentAddress.take(address, now);
  }

  // Its own budget: a lookup is no report, and no report's quota pays for it.
  limitIncidentLookup(att, guard) {
    const now = this.host.now();
    const address = ipGroup(att.ip);
    if (!this.guards.incidentLookupAll.allows('all', now) || !this.guards[guard].allows(address, now)) fail('limit', 'too many lookups');
    this.guards.incidentLookupAll.take('all', now);
    this.guards[guard].take(address, now);
  }

  limitIncidentDump(att) {
    const now = this.host.now();
    const address = ipGroup(att.ip);
    if (!this.guards.incidentLookupAll.allows('all', now) || !this.guards.incidentDumpAddress.allows(address, now)) fail('limit', 'too many uploads');
    this.guards.incidentLookupAll.take('all', now);
    this.guards.incidentDumpAddress.take(address, now);
  }

  newTicket() {
    let ticket;
    do ticket = `ALN-${this.randomCode(6)}`;
    while (this.incidents.taken(ticket));
    return ticket;
  }

  incidentList() {
    return this.incidents.list();
  }

  incident(ticket) {
    return this.incidents.get(ticket);
  }

  incidentForAdmin(ticket) {
    const found = this.incident(ticket);
    return found ? { ...found, ...this.incidents.status(ticket), ...this.incidents.dumpSummary(ticket), ...sessionEndOf(found.log_text) } : null;
  }

  incidentDump(ticket) {
    const content = this.incidents.dumpContent(ticket);
    return content ? { file: this.incidents.dump(ticket).file, bytes: content } : null;
  }

  setIncidentStatus(ticket, change) {
    return this.incidents.setStatus(ticket, change, this.host.now());
  }

  deleteIncident(ticket) {
    return this.incidents.remove(ticket);
  }

  requireFriendRoom(a, b) {
    if (this.friendCount(a) >= LIMITS.friends || this.friendCount(b) >= LIMITS.friends) fail('limit', 'friend list full');
  }

  // Players who kept the default name stay apart. Salted, so an alias cannot be checked against an account.
  displayName(account, name) {
    if (name !== DEFAULT_NAME) return name;
    return `${DEFAULT_NAME}-${sha256Hex(`${this.salt}|alias|${account}`).slice(0, 4).toUpperCase()}`;
  }

  // Beside `name`, never in place of it: the game matches room members to friends by the real name.
  shownAs(account, name) {
    const shown = this.displayName(account, name);
    return shown === name ? {} : { display_name: shown };
  }

  // ---- public lobby ----
  // Presence is the socket's own attachment, so publishing writes no SQL and it ends with the socket. `player` is random
  // for each publish: it names a row of this list and nothing else.
  showInLobby(att, now) {
    att.lobby = { player: this.randomHex(16), since: now, seen: now };
  }

  hideFromLobby(account) {
    for (const { conn, att } of this.sockets()) {
      if (att.account !== account || !att.lobby) continue;
      delete att.lobby;
      conn.setAttachment(att);
    }
  }

  // Everyone listed now, newest first, one row per account. Keepalives never reach this object, so the host says when
  // the last one passed.
  lobbyEntries() {
    const oldest = this.host.now() - LIMITS.lobbyStaleMs;
    const listed = this.sockets().filter(({ conn, att }) => att.lobby && Math.max(att.lobby.seen, conn.keepaliveAt()) >= oldest);
    listed.sort((a, b) => b.att.lobby.since - a.att.lobby.since || a.att.lobby.player.localeCompare(b.att.lobby.player));
    const entries = new Map();
    for (const s of listed) if (!entries.has(s.att.account)) entries.set(s.att.account, s);
    return [...entries.values()];
  }

  // Selects instead of expireRequests(): reading the list writes nothing.
  lobbyRelations(account) {
    const since = this.host.now() - LIMITS.requestDays * DAY_MS;
    const accounts = (query, key) => new Set(this.host.sql.all(query, account, since).map((r) => r[key]));
    const friends = new Set(this.friendsOf(account));
    const incoming = accounts('SELECT sender FROM friend_requests WHERE target = ? AND ms >= ?', 'sender');
    const outgoing = accounts('SELECT target FROM friend_requests WHERE sender = ? AND ms >= ?', 'target');
    return (other) => {
      if (friends.has(other)) return 'friend';
      if (incoming.has(other)) return 'incoming';
      return outgoing.has(other) ? 'pending' : 'none';
    };
  }

  // The country only for a player who shares statistics; someone who opted out shows no profile information at all.
  lobbyCountry(account) {
    const row = this.host.sql.get('SELECT country, statistics FROM unx_players WHERE account = ?', account);
    return row && row.statistics === 1 && row.country ? { country: row.country } : {};
  }

  lobbyRefused(what) {
    this.diagnose('public_lobby_limited');
    fail('limit', what);
  }

  limitLobbyPublish(att) {
    if (this.exempt(att) || this.guards.lobbyPublishAccount.take(att.account, this.host.now())) return;
    this.lobbyRefused('publishing too fast');
  }

  limitLobbyList(att) {
    if (this.exempt(att)) return;
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { lobbyListAccount, lobbyListAddress } = this.guards;
    if (!lobbyListAccount.allows(att.account, now) || !lobbyListAddress.allows(address, now)) this.lobbyRefused('listing too fast');
    lobbyListAccount.take(att.account, now);
    lobbyListAddress.take(address, now);
  }

  // Only someone listed themselves can reach a listed player, and only for as long as that player stays listed.
  lobbyTarget(att, player) {
    if (typeof player !== 'string' || !LOBBY_PLAYER.test(player)) fail('bad_request', 'player');
    if (!att.lobby) fail('not_visible');
    if (!this.exempt(att) && !this.guards.lobbyRequestAccount.take(att.account, this.host.now())) this.lobbyRefused('asking too fast');
    const entry = this.lobbyEntries().find((e) => e.att.lobby.player === player);
    if (!entry) fail('not_found');
    return this.accountRow(entry.att.account);
  }

  accountByCode(text) {
    return this.host.sql.get('SELECT * FROM accounts WHERE code = ?', normalizeFriendCode(text)) ?? fail('not_found');
  }
}

const HANDLERS = {
  hello(att, msg) {
    if (att.hello) fail('bad_request', 'already greeted');
    if (msg.proto !== PROTOCOL) {
      if (!att.protoRejected) this.countReject('lobby_protocol', ipGroup(att.ip));
      att.protoRejected = true;
      fail('proto');
    }
    if (typeof msg.game !== 'string' || !/^[A-Za-z0-9._-]{1,32}$/.test(msg.game)) fail('bad_request', 'game');
    if (msg.game !== GAME) {
      if (!att.protoRejected) this.countReject('lobby_game', ipGroup(att.ip));
      att.protoRejected = true;
      fail('wrong_game');
    }
    if (msg.build !== undefined && (typeof msg.build !== 'string' || !BUILD.test(msg.build))) fail('bad_request', 'build');
    const account = decimalId(msg.account);
    if (typeof msg.secret !== 'string' || !/^[0-9a-f]{64}$/.test(msg.secret)) fail('bad_request', 'secret');
    const name = cleanText(msg.name ?? '', LIMITS.nameChars) || 'Player';
    const hash = sha256Hex(msg.secret);
    const now = this.host.now();
    const presence = msg.presence !== false;
    let row = this.accountRow(account);
    if (row && row.secret_hash !== hash) fail('unauthorized');
    this.limitHello(att, account, now);
    let newSession = presence;
    if (!row) {
      const ipKey = this.ipKey(att.ip);
      if (!(this.local && isLocalAddress(att.ip))) {
        this.host.sql.run('DELETE FROM registrations WHERE ms < ?', now - DAY_MS);
        const recent = this.host.sql.get('SELECT COUNT(*) AS n FROM registrations WHERE ip = ?', ipKey).n;
        if (recent >= LIMITS.registrationsPerIpPerDay) fail('limit', 'too many new accounts');
      }
      row = this.registerAccount(account, hash, name, presence);
      this.host.sql.run('INSERT INTO registrations (ip, ms) VALUES (?, ?)', ipKey, now);
    } else {
      newSession = presence && now - row.session >= PROTECTION.sessionWindowMs;
      this.touchAccount(row, name, now, newSession);
    }
    const wasOnline = presence && this.presentSockets(account).length > 0;
    const online = isInt(msg.online_protocol, 1, 0xffff) ? msg.online_protocol : 0;
    const version = cleanText(msg.version ?? '', LIMITS.versionChars);
    const platform = cleanText(msg.platform ?? '', LIMITS.platformChars);
    Object.assign(att, { hello: true, account, name, presence, game: msg.game, build: msg.build ?? '', room: 0, member: 0,
      online_protocol: online, version, platform, relay: msg.relay === true });
    if (att.relay) this.relays.negotiated(att);
    if (msg.lobby === true && presence && LOBBY_NAME.test(name)) this.showInLobby(att, now);
    this.index = null;
    if (presence && !wasOnline) this.notifyFriends(account, { ev: 'friend.online', account, name });
    if (newSession) this.track(() => this.metrics.session(att));
    else if (presence) this.diagnose('hello_reconnect_deduped');
    this.diagnose('hello_accepted');
    return { account, name, friend_code: formatFriendCode(row.code), ip: att.ip, time: now,
      capabilities: { ...CAPABILITIES, unx: UNX_CAPABILITY, invasion: INVASION_CAPABILITY }, profile: this.unx.profile(account), backend: BACKEND_VERSION };
  },

  'profile.get'(att) {
    return this.unx.profile(att.account);
  },

  'profile.set'(att, msg) {
    if (!this.exempt(att)) {
      const now = this.host.now();
      if (!this.guards.unxAccount.allows(att.account, now)) fail('limit', 'too many profile changes');
      this.guards.unxAccount.take(att.account, now);
    }
    if (msg.statistics !== undefined && typeof msg.statistics !== 'boolean') fail('bad_request', 'statistics');
    if (msg.country === undefined && msg.statistics === undefined) fail('bad_request', 'country');
    let saved = {};
    if (msg.country !== undefined) {
      saved = this.unx.setCountry(att.account, msg.country);
      if (!saved) fail('bad_request', 'country');
    }
    if (typeof msg.statistics === 'boolean') saved = { ...saved, ...this.unx.setStatistics(att.account, msg.statistics) };
    return saved;
  },

  // The launcher's Rankings page: the account's own ranking eligibility (rankings.js standing). Read-only.
  'rankings.me'(att) {
    if (!this.exempt(att)) {
      const now = this.host.now();
      if (!this.guards.unxAccount.allows(att.account, now)) fail('limit', 'too many requests');
      this.guards.unxAccount.take(att.account, now);
    }
    return this.unx.rankings.standing(att.account);
  },

  // The original UNX services for the game's virtual endpoint (unx.js). Its own limits refuse quietly: a flood of UNX
  // requests must never close the socket that carries rooms, friends and invitations.
  'unx.request'(att, msg) {
    if (typeof msg.req !== 'string' || msg.req.length > 40) fail('bad_request', 'req');
    if (msg.data !== undefined && !isObject(msg.data)) fail('bad_request', 'data');
    if (msg.client !== undefined && !isObject(msg.client)) fail('bad_request', 'client');
    if (!this.exempt(att)) {
      const now = this.host.now();
      const group = ipGroup(att.ip);
      const score = msg.req.startsWith('score.');
      const account = score ? this.guards.scoreAccount : this.guards.unxAccount;
      if (!account.allows(att.account, now) || !this.guards.unxAddress.allows(group, now)) {
        this.diagnose('unx_limited');
        return { status: 'bad_req', limited: true, reason: 'rate_limited', note: 'refused: too many requests', retry_ms: Math.ceil(1000 / (score ? PROTECTION.scoreAccount : PROTECTION.unxAccount).perSecond) };
      }
      account.take(att.account, now);
      this.guards.unxAddress.take(group, now);
    }
    this.diagnose('unx_request');
    const answer = ONLINE_MISSION_REQUESTS.includes(msg.req) ? this.missions.handle(att, msg) : this.unx.handle(att, msg);
    if (answer === SIGN_IN_AGAIN) fail('link_lost');
    // A successful login empties the game's own list (remove_all_online_missions): its next view needs the whole list.
    if (msg.req === 'login' && answer?.status === 'ok') {
      this.missions.forget(att.cid);
      this.keepLogin(att);
    }
    return answer;
  },

  worlds(att) {
    const rooms = this.host.sql.all('SELECT id FROM rooms WHERE game = ? AND build = ?', att.game, att.build ?? '');
    let members = 0;
    for (const r of rooms) members += this.host.sql.get('SELECT COUNT(*) AS n FROM members WHERE room = ?', r.id).n;
    return { worlds: [{ world: 1, rooms: rooms.length, members }] };
  },

  udp(att, msg) {
    if (!isInt(msg.port, 1, 0xffff)) fail('bad_request', 'port');
    const lanIn = msg.lan ?? [];
    if (!Array.isArray(lanIn) || lanIn.length > LIMITS.lanCandidates) fail('bad_request', 'lan');
    const lan = [];
    for (const c of lanIn) {
      if (!isObject(c) || !isInt(c.port, 1, 0xffff)) fail('bad_request', 'lan');
      if (['private', 'loopback', 'link'].includes(ipv4Kind(c.ip))) lan.push({ ip: c.ip, port: c.port });
    }
    const rows = att.room ? this.memberRows(att.room) : [];
    const me = rows.find((m) => m.member === att.member);
    const lanText = JSON.stringify(lan);
    const differs = (ip) => me.ip !== att.ip || me.public_ip !== ip || me.port !== msg.port || me.lan !== lanText;
    if (me && differs(this.claimedIp(att, msg))) this.limitWrite(att, 'state');
    const publicIp = this.advertisedIp(att, msg, lan);
    att.udp = { ip: att.ip, public_ip: publicIp, port: msg.port, lan };
    if (me) {
      const changed = differs(publicIp);
      if (changed) {
        this.host.sql.run('UPDATE members SET ip = ?, public_ip = ?, port = ?, lan = ? WHERE room = ? AND member = ?', att.ip,
          publicIp, msg.port, lanText, att.room, att.member);
        Object.assign(me, { ip: att.ip, public_ip: publicIp, port: msg.port, lan: lanText });
      }
      if (changed || !publicIp) for (const other of rows) if (other.member !== att.member) this.sendPeer(att.room, me, other);
    }
    return { ip: att.ip, port: msg.port, ...(publicIp && { public_ip: publicIp }) };
  },

  'room.create'(att, msg) {
    if (att.room) fail('in_room');
    requireBuild(att);
    if (!isInt(msg.world, 0, 0xffff) || !isInt(msg.slots, 1, MEMBER_IDS.length)) fail('bad_request', 'room');
    const flags = uint32(msg.flags ?? 0);
    const ints = merge([], intAttrs(msg.ints), LIMITS.intAttrsPerRoom);
    const world = correctedWorld(ints, msg.world);
    const binInt = merge([], binAttrs(msg.bin_int), LIMITS.binAttrsPerArray);
    const binExt = merge([], binAttrs(msg.bin_ext), LIMITS.binAttrsPerArray);
    const memberBin = binAttrs(msg.member_bin);
    this.limitRoomCreate(att);
    const last = Number(this.meta('room_id') ?? FIRST_ROOM_ID - 1);
    const id = last + 1;
    this.setMeta('room_id', id);
    let code;
    do code = this.randomCode(6);
    while (this.host.sql.get('SELECT 1 AS x FROM rooms WHERE code = ?', code));
    this.host.sql.run(`INSERT INTO rooms (id, game, world, slots, flags, owner, code, key, ints, bin_int, bin_ext, created,
      online_protocol, peak_members, platforms, build) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 1, ?, ?)`, id, att.game,
    world, msg.slots, (flags & ~FLAG_FULL) >>> 0, MEMBER_IDS[0], code, this.randomHex(16), JSON.stringify(ints),
    JSON.stringify(binInt), JSON.stringify(binExt), this.host.now(), att.online_protocol ?? 0, platformBit(att.platform), att.build);
    this.insertMember(att, id, MEMBER_IDS[0], memberBin);
    att.room = id;
    att.member = MEMBER_IDS[0];
    this.track(() => this.metrics.count('rooms_created'));
    this.diagnose('room_create_accepted');
    return { room: this.fullRoom(this.roomRow(id)), me: MEMBER_IDS[0] };
  },

  'room.search'(att, msg) {
    requireBuild(att);
    const from = isInt(msg.from, 1, 0x7fffffff) ? msg.from : 1;
    const count = isInt(msg.count, 1, LIMITS.searchMax) ? msg.count : LIMITS.searchMax;
    let rooms;
    if (msg.code !== undefined) {
      if (typeof msg.code !== 'string') fail('bad_request', 'code');
      rooms = this.host.sql.all('SELECT * FROM rooms WHERE game = ? AND code = ?', att.game, msg.code.toUpperCase().trim())
        .filter((room) => !(room.flags & FLAG_CLOSED));
    } else {
      if (!isInt(msg.world, 0, 0xffff)) fail('bad_request', 'world');
      const mask = uint32(msg.flag_mask ?? 0);
      const value = uint32(msg.flag_value ?? 0);
      const filters = msg.filters ?? [];
      if (!Array.isArray(filters)) fail('bad_request', 'filters');
      const checks = filters.slice(0, LIMITS.filters).map((f) => {
        if (!Array.isArray(f) || f.length !== 3 || !isInt(f[0], 0, 0xffff) || !isInt(f[1], 1, 6)) fail('bad_request', 'filter');
        return [f[0], f[1], uint32(f[2])];
      });
      rooms = this.host.sql.all('SELECT * FROM rooms WHERE game = ? AND (? = 0 OR world = ?) ORDER BY id', att.game,
        msg.world, msg.world).filter((room) => {
        if (room.flags & (FLAG_CLOSED | FLAG_HIDDEN)) return false;
        if (((room.flags & mask) >>> 0) !== ((value & mask) >>> 0)) return false;
        const ints = new Map(JSON.parse(room.ints));
        return checks.every(([id, op, want]) => {
          const have = ints.get(id) ?? 0;
          return [have === want, have !== want, have < want, have <= want, have > want, have >= want][op - 1];
        });
      });
    }
    const open = [];
    let incompatible = 0;
    for (const room of rooms) {
      const members = this.memberRows(room.id);
      if (members.length >= room.slots) continue;
      if (compatible(att, room)) open.push(this.briefRoom(room, members));
      else incompatible++;
    }
    return { total: open.length, from, rooms: open.slice(from - 1, from - 1 + count), incompatible };
  },

  'room.join'(att, msg) {
    if (att.room) fail('in_room');
    requireBuild(att);
    let room;
    if (msg.code !== undefined) {
      if (typeof msg.code !== 'string') fail('bad_request', 'code');
      room = this.host.sql.get('SELECT * FROM rooms WHERE code = ?', msg.code.toUpperCase().trim()) ?? null;
    } else {
      room = this.roomRow(Number(decimalId(msg.room)));
    }
    if (!room || room.game !== att.game) this.joinFailed('not_found');
    if (!compatible(att, room)) {
      this.countReject(room.build === att.build ? 'online_protocol' : 'build', att.account);
      const owner = this.memberRow(room.id, room.owner);
      this.joinFailed('incompatible', { online_protocol: room.online_protocol, build: room.build, ...clientOf(owner) });
    }
    const role = requestedRole(msg.role);
    if (role === undefined) fail('bad_request', 'role');
    const members = this.memberRows(room.id);
    if (members.length >= room.slots) this.joinFailed('full');
    if (room.flags & FLAG_CLOSED) this.joinFailed('closed');
    const refusal = role === INVADER ? this.invaderRefusal(att, room, members) : null;
    if (refusal) this.joinFailed(refusal);
    // The game finds its own player among the members by online id: two members must never share one.
    if (members.some((m) => m.name.toLowerCase() === att.name.toLowerCase())) this.joinFailed('name_taken');
    const taken = new Set(members.map((m) => m.member));
    const memberId = MEMBER_IDS.slice(0, room.slots).find((id) => !taken.has(id));
    if (!memberId) this.joinFailed('full');
    const memberBin = binAttrs(msg.member_bin);
    this.limitRoomJoin(att);
    const roomId = room.id;
    const now = this.host.now();
    // One transaction: a failure part way must leave no seat, no encounter and no room change behind.
    const { joined, answer } = this.stage('admission', () => this.host.sql.transaction(() => {
      this.insertMember(att, roomId, memberId, memberBin, role);
      let written = [];
      if (role === INVADER) {
        written = [...recordEncounter(this.host.sql, now, INVADER_SIDE, [att.account]),
          ...recordEncounter(this.host.sql, now, DEFENDER_SIDE, members.map((m) => m.account))];
      } else if (members.some((m) => m.role === INVADER)) {
        written = recordEncounter(this.host.sql, now, DEFENDER_SIDE, [att.account]);
      }
      if (role === INVADER || written.length) this.saveAdmission(roomId, memberId, { seq: msg.seq, at: now, written, ...withLogin(att.hero, att.cid) });
      this.host.sql.run('UPDATE rooms SET peak_members = MAX(peak_members, ?) WHERE id = ? AND peak_members > 0', members.length + 1,
        roomId);
      this.host.sql.run('UPDATE rooms SET platforms = platforms | ? WHERE id = ? AND platforms > 0', platformBit(att.platform), roomId);
      return { joined: this.memberView(this.memberRow(roomId, memberId)), answer: { room: this.fullRoom(this.roomRow(roomId)), me: memberId } };
    }));
    this.failure.committed = true;
    att.room = roomId;
    att.member = memberId;
    if (role === INVADER) this.track(() => this.tally('activity', 'invasions_admitted'));
    // Sent once the seat is stored: the host must never learn of a member whose join then fails.
    this.later(() => {
      this.toRoom(roomId, { ev: 'room.member_joined', room: String(roomId), member: { ...joined, ...(role === INVADER && { role: INVADER }) } },
        memberId);
      this.exchangeEndpoints(roomId, memberId);
    });
    this.missions.changed();
    this.track(() => this.metrics.count('room_joins'));
    return answer;
  },

  // A room's external data as a search shows it (GetRoomDataExternalList): own room, or a room the game could find.
  'room.external'(att, msg) {
    requireBuild(att);
    if (!Array.isArray(msg.rooms) || msg.rooms.length < 1 || msg.rooms.length > LIMITS.searchMax) fail('bad_request', 'rooms');
    const rooms = [];
    for (const text of msg.rooms) {
      const room = this.visibleRoom(att, Number(decimalId(text)));
      if (room) rooms.push(this.briefRoom(room, this.memberRows(room.id)));
    }
    return { rooms };
  },

  // Who is in a room (GetRoomMemberDataExternalList): names and the owner only.
  'room.members'(att, msg) {
    requireBuild(att);
    const room = this.visibleRoom(att, Number(decimalId(msg.room))) ?? fail('not_found');
    return { members: this.memberRows(room.id).map((m) => ({ id: m.member, name: m.name, owner: m.member === room.owner })) };
  },

  'room.leave'(att, msg) {
    if (msg.abandoned !== undefined) return this.releaseAbandoned(att, msg);
    if (!att.room || Number(decimalId(msg.room)) !== att.room) return {};
    // `cancel` names the room.join its sender no longer waits for; the seat of any other join stays.
    if (msg.cancel !== undefined) {
      const seat = this.memberRow(att.room, att.member);
      if (!seat || admissionOf(seat)?.seq !== msg.cancel) return {};
      this.forfeitAdmission(att.room, seat, this.host.now());
    }
    const { room, member } = att;
    att.room = 0;
    att.member = 0;
    this.removeMember(room, member, 'leave');
    this.tally('activity', 'room_leaves');
    return {};
  },

  // Retakes a seat held after a lost connection (LIMITS.graceMs). The events held for it follow the answer, then the
  // endpoints: peer events are not held, so a member who joined meanwhile is known only from here.
  'room.resume'(att, msg, conn) {
    if (att.room) fail('in_room');
    const roomId = Number(decimalId(msg.room));
    if (!isInt(msg.member, 1, 0xffff)) fail('bad_request', 'member');
    const member = this.memberRow(roomId, msg.member);
    if (!member || member.account !== att.account) fail('not_found');
    if (member.grace_until !== null && member.grace_until <= this.host.now()) fail('not_found');
    const found = this.socketByCid(member.conn);
    const old = found && found.att.cid !== att.cid ? found : null;
    if (!old && member.grace_until === null && member.conn !== null) fail('not_found');
    this.relays.forgetMember(roomId, msg.member);
    if (old) this.unseat(old);
    const udp = memberEndpoint(att);
    // Only the connection's successor retakes a seat, so its login still stands.
    att.hero ??= seatLogin(member);
    this.host.sql.run(`UPDATE members SET conn = ?, grace_until = NULL, held = '[]', name = ?, ip = ?, public_ip = ?, port = ?,
      lan = ?, admission = ? WHERE room = ? AND member = ?`, att.cid, att.name, udp.ip, udp.public_ip, udp.port,
      JSON.stringify(udp.lan), heldBy(member, att.hero, att.cid), roomId, msg.member);
    att.room = roomId;
    att.member = msg.member;
    const held = JSON.parse(member.held);
    this.later(() => {
      for (const event of held) this.send(conn, event);
      this.exchangeEndpoints(roomId, msg.member);
    });
    return { room: this.fullRoom(this.roomRow(roomId)), me: msg.member };
  },

  'room.set_internal'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    const mask = uint32(msg.flag_mask ?? 0);
    const value = uint32(msg.flag_value ?? 0);
    const changed = binAttrs(msg.bin_int);
    const binInt = merge(JSON.parse(room.bin_int), changed, LIMITS.binAttrsPerArray);
    const flags = (((room.flags & ~mask) | (value & mask)) & ~FLAG_FULL) >>> 0;
    const binIntText = JSON.stringify(binInt);
    if (flags === room.flags && binIntText === room.bin_int) return {};
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE rooms SET flags = ?, bin_int = ? WHERE id = ?', flags, binIntText, room.id);
    const count = this.memberRows(room.id).length;
    this.toRoom(room.id, { ev: 'room.internal', room: String(room.id), flags: this.roomFlags({ ...room, flags }, count),
      bin_int: changed }, att.member);
    this.missions.changed();
    return {};
  },

  'room.set_external'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    const ints = merge(JSON.parse(room.ints), intAttrs(msg.ints), LIMITS.intAttrsPerRoom);
    const world = worldOf(ints, room.world);
    const sent = binAttrs(msg.bin_ext);
    const binExt = merge(JSON.parse(room.bin_ext), sent, LIMITS.binAttrsPerArray);
    // Counted before the write budget, which must not lose it, and never from the invader should it own the room.
    if (readDescription(sent)?.invaders && this.memberRow(room.id, att.member).role !== INVADER) this.establishInvasion(room.id);
    const intsText = JSON.stringify(ints);
    const binExtText = JSON.stringify(binExt);
    if (world === room.world && intsText === room.ints && binExtText === room.bin_ext) return {};
    this.limitWrite(att, 'state');
    this.host.sql.run('UPDATE rooms SET world = ?, ints = ?, bin_ext = ? WHERE id = ?', world, intsText, binExtText, room.id);
    this.missions.changed();
    return {};
  },

  'room.kick'(att, msg) {
    const room = this.requireRoom(att, msg.room);
    this.requireOwner(att, room);
    if (!isInt(msg.member, 1, 0xffff) || msg.member === att.member) fail('bad_request', 'member');
    const target = this.memberRow(room.id, msg.member);
    if (!target) fail('not_found');
    const s = this.socketByCid(target.conn);
    if (s) {
      s.att.room = 0;
      s.att.member = 0;
      s.conn.setAttachment(s.att);
      this.send(s.conn, { ev: 'room.kicked', room: String(room.id) });
    }
    this.removeMember(room.id, msg.member, 'kicked');
    return {};
  },

  // POST /v1/sessions: the session of the caller's own room, which only its owner creates. `data` is the game's 16-byte
  // session data (room id, world, server, seats); a joiner reads it back to find the room.
  'session.create'(att, msg) {
    if (!att.room) fail('not_found', 'not in a room');
    const room = this.roomRow(att.room) ?? fail('not_found');
    this.requireOwner(att, room);
    if (typeof msg.private !== 'boolean' || !isInt(msg.max, 1, LIMITS.sessionMaxUsers)) fail('bad_request', 'session');
    const data = hexBytes(msg.data ?? '', LIMITS.sessionDataBytes);
    if (data.length !== LIMITS.sessionDataBytes * 2) fail('bad_request', 'data');
    const existing = this.roomSession(room.id);
    const isPrivate = msg.private ? 1 : 0;
    if (existing && existing.private === isPrivate && existing.max === msg.max && existing.data === data &&
      existing.owner === att.account) {
      return { session: existing.id };
    }
    this.limitWrite(att, 'state');
    if (existing) {
      this.host.sql.run('UPDATE room_sessions SET private = ?, max = ?, data = ?, owner = ? WHERE id = ?', msg.private ? 1 : 0,
        msg.max, data, att.account, existing.id);
      return { session: existing.id };
    }
    const id = this.newSessionId();
    this.host.sql.run('INSERT INTO room_sessions (id, room, owner, private, max, data, created) VALUES (?, ?, ?, ?, ?, ?, ?)', id,
      room.id, att.account, msg.private ? 1 : 0, msg.max, data, this.host.now());
    this.tally('activity', 'sessions_created');
    return { session: id };
  },

  // POST /v1/sessions/{id}/members: may this player enter the session's room? The seat itself is JoinRoom's.
  'session.join'(att, msg) {
    const { room } = this.sessionRoom(att, msg.session);
    if (this.memberRows(room.id).length >= room.slots) this.joinFailed('full');
    return {};
  },

  // GET /v1/sessions/{id}/sessionData.
  'session.data'(att, msg) {
    const { session } = this.sessionRoom(att, msg.session);
    return { data: session.data };
  },

  // PUT /v1/sessions/{id} with a new privacy (the squad's invite-only setting changed).
  'session.update'(att, msg) {
    const session = this.sessionRow(msg.session) ?? fail('not_found');
    const room = this.roomRow(session.room);
    if (!room || att.room !== room.id) fail('not_found', 'not in that room');
    this.requireOwner(att, room);
    if (msg.private === undefined) return {};
    if (typeof msg.private !== 'boolean') fail('bad_request', 'private');
    if ((session.private === 1) !== msg.private) {
      this.limitWrite(att, 'state');
      this.host.sql.run('UPDATE room_sessions SET private = ? WHERE id = ?', msg.private ? 1 : 0, session.id);
    }
    return {};
  },

  // DELETE /v1/sessions/{id}: the owner ends it (no one can join through it any more); a member's leave changes nothing.
  'session.leave'(att, msg) {
    const session = this.sessionRow(msg.session);
    if (session && session.owner === att.account) {
      this.host.sql.run('DELETE FROM invitations WHERE session = ?', session.id);
      this.host.sql.run('DELETE FROM room_sessions WHERE id = ?', session.id);
    }
    return {};
  },

  // The game's Invitation dialog (send): friends invited to the sender's session.
  'invite.send'(att, msg) {
    const session = this.sessionRow(msg.session) ?? fail('not_found');
    const room = this.roomRow(session.room);
    if (!room || att.room !== room.id) fail('not_found', 'not in that room');
    const targets = msg.to;
    if (!Array.isArray(targets) || targets.length < 1 || targets.length > LIMITS.invitesPerSend) fail('bad_request', 'to');
    const message = msg.message === undefined ? '' : cleanText(msg.message, LIMITS.inviteMessageChars);
    this.expireInvitations();
    const sent = [];
    for (const text of targets) {
      const target = decimalId(text);
      if (target === att.account || !this.areFriends(att.account, target)) fail('not_friends');
      const pending = this.host.sql.get(`SELECT COUNT(*) AS n FROM invitations WHERE target = ? AND state = 'pending'`, target).n;
      if (pending >= LIMITS.invitesPending) fail('limit', 'too many pending invitations');
      this.limitWrite(att, 'friend');
      this.host.sql.run(`DELETE FROM invitations WHERE session = ? AND target = ? AND state = 'pending'`, session.id, target);
      const id = this.randomHex(16);
      this.host.sql.run('INSERT INTO invitations (id, session, sender, target, ms, state) VALUES (?, ?, ?, ?, ?, ?)', id,
        session.id, att.account, target, this.host.now(), 'pending');
      sent.push(target);
      const row = this.host.sql.get('SELECT * FROM invitations WHERE id = ?', id);
      const event = { ev: 'invite.received', message, ...this.invitationView(row, {}) };
      delete event.joinable;
      this.later(() => this.notifyAccount(target, event));
    }
    this.tally('activity', 'invites_sent', sent.length);
    return { sent: sent.length };
  },

  // Invitations waiting for this player's answer, newest first.
  'invite.list'(att) {
    this.expireInvitations();
    const rows = this.host.sql.all(`SELECT * FROM invitations WHERE target = ? AND state = 'pending' ORDER BY ms DESC LIMIT ?`,
      att.account, LIMITS.invitesPending);
    return { invitations: rows.map((row) => this.invitationView(row, att)).filter((v) => v.build) };
  },

  // Accept or Decline. An accepted invitation answers with its session, which the game joins natively.
  'invite.answer'(att, msg) {
    if (typeof msg.invitation !== 'string' || !INVITATION_ID.test(msg.invitation)) fail('bad_request', 'invitation');
    if (typeof msg.accept !== 'boolean') fail('bad_request', 'accept');
    this.expireInvitations();
    const row = this.host.sql.get('SELECT * FROM invitations WHERE id = ? AND target = ?', msg.invitation, att.account);
    if (!row) fail('not_found');
    const view = this.invitationView(row, att);
    const answer = msg.accept ? { session: row.session, joinable: view.joinable, build: view.build } : {};
    const state = msg.accept ? 'accepted' : 'declined';
    if (row.state === state) return answer;
    this.limitWrite(att, 'friend');
    this.host.sql.run('UPDATE invitations SET state = ? WHERE id = ?', state, row.id);
    this.tally('activity', msg.accept ? 'invites_accepted' : 'invites_declined');
    this.later(() => this.notifyAccount(row.sender, { ev: 'invite.answered', invitation: row.id, account: att.account,
      name: att.name, accept: msg.accept }));
    return answer;
  },

  // PUT /v1/users/{id}/invitations/{id} {"usedFlag":true}.
  'invite.used'(att, msg) {
    if (typeof msg.invitation !== 'string' || !INVITATION_ID.test(msg.invitation)) fail('bad_request', 'invitation');
    this.host.sql.run(`UPDATE invitations SET state = 'used' WHERE id = ? AND target = ? AND state <> 'used'`, msg.invitation,
      att.account);
    return {};
  },

  // Room chat: never stored, never held for a seat in its grace period.
  chat(att, msg) {
    if (!att.room) fail('not_found', 'not in a room');
    const bucket = takeToken(att.rc, BUCKETS.chat, this.host.now());
    if (!bucket) fail('limit', 'slow down');
    att.rc = bucket;
    const text = cleanText(msg.text, LIMITS.chatChars);
    if (!text) fail('bad_request', 'empty');
    const roomId = att.room;
    const event = { ev: 'chat', room: String(roomId), member: att.member, account: att.account, name: att.name, text };
    this.later(() => this.toRoom(roomId, event, 0, false));
    return {};
  },

  'presence.set'(att, msg) {
    const data = hexBytes(msg.data ?? '', LIMITS.presenceDataBytes);
    const status = hexBytes(msg.status ?? '', LIMITS.presenceStatusBytes);
    att.pdata = data || undefined;
    att.pstatus = data && status ? status : undefined;
    return {};
  },

  'friends.list'(att) {
    return { friends: this.friendsOf(att.account).map((f) => this.friendView(f, att)) };
  },

  'friends.requests'(att) {
    this.expireRequests();
    const named = (rows, key) => rows.map((r) => {
      const name = this.accountRow(r[key])?.name ?? '';
      return { account: r[key], name, ...this.shownAs(r[key], name), ms: r.ms };
    });
    return {
      incoming: named(this.host.sql.all('SELECT sender, ms FROM friend_requests WHERE target = ? ORDER BY ms', att.account), 'sender'),
      outgoing: named(this.host.sql.all('SELECT target, ms FROM friend_requests WHERE sender = ? ORDER BY ms', att.account), 'target'),
    };
  },

  'friends.add'(att, msg) {
    const target = msg.player !== undefined ? this.lobbyTarget(att, msg.player) : this.accountByCode(msg.code);
    if (target.account === att.account) fail('bad_request', 'own code');
    const result = { account: target.account, name: target.name, ...this.shownAs(target.account, target.name) };
    if (this.areFriends(att.account, target.account)) return { ...result, state: 'friends' };
    this.expireRequests();
    if (this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', target.account, att.account)) {
      this.requireFriendRoom(att.account, target.account);
      this.limitWrite(att, 'friend');
      this.makeFriends(att.account, target.account);
      this.notifyAccount(target.account, { ev: 'friend.added', friend: this.friendView(att.account, { game: att.game }) });
      return { ...result, state: 'friends' };
    }
    if (this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', att.account, target.account)) {
      return { ...result, state: 'pending' };
    }
    const outgoing = this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests WHERE sender = ?', att.account).n;
    const incoming = this.host.sql.get('SELECT COUNT(*) AS n FROM friend_requests WHERE target = ?', target.account).n;
    if (outgoing >= LIMITS.pendingOut || incoming >= LIMITS.pendingIn) fail('limit', 'too many pending requests');
    this.requireFriendRoom(att.account, target.account);
    this.limitWrite(att, 'friend');
    this.host.sql.run('INSERT INTO friend_requests (sender, target, ms) VALUES (?, ?, ?)', att.account, target.account, this.host.now());
    this.tally('activity', 'friend_requests');
    this.notifyAccount(target.account, { ev: 'friend.request', account: att.account, name: att.name });
    return { ...result, state: 'pending' };
  },

  'friends.accept'(att, msg) {
    const sender = decimalId(msg.account);
    this.expireRequests();
    if (!this.host.sql.get('SELECT 1 AS x FROM friend_requests WHERE sender = ? AND target = ?', sender, att.account)) fail('not_found');
    this.requireFriendRoom(att.account, sender);
    this.limitWrite(att, 'friend');
    this.makeFriends(att.account, sender);
    this.notifyAccount(sender, { ev: 'friend.added', friend: this.friendView(att.account, { game: att.game }) });
    return { friend: this.friendView(sender, att) };
  },

  'friends.decline'(att, msg) {
    const other = msg.player !== undefined ? this.lobbyTarget(att, msg.player).account : decimalId(msg.account);
    const before = this.host.sql.get(`SELECT COUNT(*) AS n FROM friend_requests WHERE (sender = ? AND target = ?)
      OR (sender = ? AND target = ?)`, other, att.account, att.account, other).n;
    if (!before) fail('not_found');
    this.limitWrite(att, 'friend');
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', other,
      att.account, att.account, other);
    return {};
  },

  'friends.remove'(att, msg) {
    const other = decimalId(msg.account);
    const were = this.areFriends(att.account, other);
    const pending = this.host.sql.get(`SELECT 1 AS x FROM friend_requests WHERE (sender = ? AND target = ?)
      OR (sender = ? AND target = ?)`, other, att.account, att.account, other);
    if (!were && !pending) return {};
    this.limitWrite(att, 'friend');
    this.host.sql.run('DELETE FROM friends WHERE (account = ? AND friend = ?) OR (account = ? AND friend = ?)', att.account,
      other, other, att.account);
    this.host.sql.run('DELETE FROM friend_requests WHERE (sender = ? AND target = ?) OR (sender = ? AND target = ?)', other,
      att.account, att.account, other);
    if (were) this.notifyAccount(other, { ev: 'friend.removed', account: att.account });
    if (were) this.missions.changed();
    return {};
  },

  // Opt-in only. The name and the account are the session's: nothing in the request can set them.
  'lobby.publish'(att, msg) {
    if (typeof msg.visible !== 'boolean') fail('bad_request', 'visible');
    if (!msg.visible) {
      this.hideFromLobby(att.account);
      return { visible: false };
    }
    if (att.lobby) return { visible: true };
    if (!att.presence) fail('not_found', 'no presence');
    if (!LOBBY_NAME.test(att.name)) fail('bad_request', 'name');
    this.limitLobbyPublish(att);
    this.showInLobby(att, this.host.now());
    return { visible: true };
  },

  // Only those listed may read the list. `rev` is what the client holds: an unchanged list is not sent again.
  'lobby.list'(att, msg) {
    if (msg.rev !== undefined && (typeof msg.rev !== 'string' || !LOBBY_REV.test(msg.rev))) fail('bad_request', 'rev');
    if (!att.lobby) fail('not_visible');
    this.limitLobbyList(att);
    const others = this.lobbyEntries().filter((e) => e.att.account !== att.account);
    const relation = this.lobbyRelations(att.account);
    // Ranked before the cap, so a request waiting for an answer is never the row left out.
    const ranked = others.map((e) => ({ e, state: relation(e.att.account) }));
    ranked.sort((a, b) => LOBBY_RANK[a.state] - LOBBY_RANK[b.state]);
    const players = ranked.slice(0, LIMITS.lobbyPlayers).map(({ e, state }) => ({ player: e.att.lobby.player,
      name: this.displayName(e.att.account, e.att.name), version: LOBBY_VERSION.test(e.att.version) ? e.att.version : '', state,
      ...this.lobbyCountry(e.att.account) }));
    const rev = sha256Hex(JSON.stringify(players)).slice(0, 16);
    return rev === msg.rev ? { rev, total: others.length, unchanged: true } : { rev, total: others.length, players };
  },

  // The launcher's Public Lobby rooms: what the game's own search would find, for this client's build. A row names the
  // host as shown to others and what the room says about itself; never an address, a room key or a join code.
  'rooms.list'(att, msg) {
    if (msg.rev !== undefined && (typeof msg.rev !== 'string' || !LOBBY_REV.test(msg.rev))) fail('bad_request', 'rev');
    this.limitRoomList(att);
    const rows = this.host.sql.all('SELECT * FROM rooms WHERE game = ? ORDER BY id DESC', att.game);
    // Only a listed caller can read the lobby list, so only then is a host's listing handle of any use: it lets the launcher
    // show one entry for a listed host who also has a public room.
    const listed = att.lobby ? new Map(this.lobbyEntries().map((e) => [e.att.account, e.att.lobby.player])) : new Map();
    const rooms = [];
    let incompatible = 0;
    let total = 0;
    for (const room of rows) {
      if (!publicRoom(room)) continue;
      const members = this.memberRows(room.id);
      if (!members.length) continue;
      if (!att.build || !compatible(att, room)) {
        incompatible++;
        continue;
      }
      total++;
      if (rooms.length >= LIMITS.roomList) continue;
      const owner = members.find((m) => m.member === room.owner) ?? members[0];
      const joinable = members.length < room.slots && !(room.flags & FLAG_CLOSED);
      const session = joinable ? this.roomSession(room.id) : null;
      const invasion = invasionOf(room, members, true);
      const handle = owner.account === att.account ? undefined : listed.get(owner.account);
      rooms.push({ host: this.displayName(owner.account, owner.name), ...(handle && { host_player: handle }),
        players: members.length, slots: room.slots,
        joinable, ints: JSON.parse(room.ints), version: LOBBY_VERSION.test(owner.version) ? owner.version : '',
        minutes: Math.floor((this.host.now() - room.created) / 60000),
        ...(session && !session.private && { session: session.id }),
        ...(invasion && { invasion: invasion.state, invadable: invasion.invadable && joinable }) });
    }
    const rev = sha256Hex(JSON.stringify(rooms)).slice(0, 16);
    return rev === msg.rev ? { rev, total, incompatible, unchanged: true } : { rev, total, incompatible, rooms };
  },

  // A report from the launcher's Bug Report page; only the /admin dashboard reads it back (incidents.js).
  'incident.file'(att, msg) {
    this.limitIncidentAttempt(att);
    const { incident, dump, code, detail } = readIncident(msg);
    if (!incident) fail(code, detail);
    const now = this.host.now();
    const address = ipGroup(att.ip);
    const { refusal, ticket, receipt } = this.host.sql.transaction(() => {
      const limited = this.incidents.refusal(att.account, address, now);
      if (limited) return { refusal: limited };
      const filed = { ticket: this.newTicket(), receipt: this.randomHex(32) };
      this.incidents.file(incident, filed.ticket, att.account, address, now, dump);
      this.incidents.track(filed.ticket, filed.receipt, now);
      return filed;
    });
    if (refusal) {
      this.diagnose(INCIDENT_LIMITED[refusal]);
      fail(refusal, 'report limit');
    }
    this.diagnose('incident_filed');
    return { ticket, receipt, submitted_at: now, ...(dump && { dump: 'expected', dump_chunk_bytes: INCIDENT.dumpChunkBytes }) };
  },

  // Starts or resumes the upload of the dump a report announced. The receipt proves the report is the caller's; the
  // bytes follow as binary messages on this socket, from the first byte not yet stored.
  'incident.dump'(att, msg) {
    this.limitIncidentDump(att);
    const claim = readClaim(msg);
    if (!claim || this.incidents.claimed(claim) === null) fail('not_found');
    const dump = this.incidents.dump(claim.ticket);
    if (!dump) fail('bad_request', 'no crash dump was announced for this report');
    if (dump.complete) {
      att.up = null;
      return { stored: dump.bytes, bytes: dump.bytes, complete: true };
    }
    const stored = this.incidents.dumpStored(claim.ticket);
    att.up = { ticket: claim.ticket, at: stored, total: dump.bytes };
    return { stored, bytes: dump.bytes, complete: false };
  },

  'incident.dump_end'(att, msg) {
    const claim = readClaim(msg);
    if (!claim || this.incidents.claimed(claim) === null) fail('not_found');
    const dump = this.incidents.dump(claim.ticket);
    if (!dump) fail('bad_request', 'no crash dump was announced for this report');
    const up = att.up?.ticket === claim.ticket ? att.up : null;
    att.up = null;
    if (up?.refused) fail('bad_request', 'not a minidump');
    if (!this.incidents.completeDump(claim.ticket)) fail('dump_incomplete', 'the dump is not complete', { stored: this.incidents.dumpStored(claim.ticket) });
    this.diagnose('incident_dump_stored');
    return { stored: dump.bytes, bytes: dump.bytes, complete: true };
  },

  // The launcher's My reports: what became of the reports it holds receipts for.
  'incident.status'(att, msg) {
    this.limitIncidentLookup(att, 'incidentStatusAddress');
    const claims = readClaims(msg);
    if (!claims) fail('bad_request', 'reports');
    return { reports: this.incidents.statuses(claims) };
  },

  'incident.read'(att, msg) {
    this.limitIncidentLookup(att, 'incidentReadAddress');
    const claim = readClaim(msg);
    if (!claim) fail('bad_request', 'receipt');
    const report = this.incidents.report(claim);
    if (!report) fail('not_found');
    return { report };
  },

  // The player's answer to a test request: the receipt proves the report is theirs, the revision that the request is still
  // the open one. No account, no free text.
  'incident.feedback'(att, msg) {
    this.limitIncidentLookup(att, 'incidentFeedbackAddress');
    const { feedback, detail } = readFeedback(msg);
    if (!feedback) fail('bad_request', detail, { detail });
    const { state, code } = this.host.sql.transaction(() => this.incidents.answer(feedback, this.host.now()));
    if (!state) fail(code);
    return state;
  },
};
