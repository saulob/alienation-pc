import assert from 'node:assert/strict';
import { test } from 'node:test';
import { makeLobby } from './harness.js';
import {
  BOUNTY_ROTATION, CATALOGUE_VERSION, ENEMIES, EXTRAS, TEMPLATES, WEAPON_CLASSES, WITHOUT_DYING_MAX_AMOUNT,
  checkEntry, makeRotation, reconcile, rotationDay,
} from '../src/bounties.js';

const DAY = 86_400_000;
const signIn = (env, name = 'Alpha') => {
  const c = env.connect('198.51.100.9');
  c.hello({ name });
  return c;
};
const get = (c) => c.call('unx.request', { req: 'getBounties' });
const withoutExpiry = ({ expires_at, ...entry }) => entry;
const entry = (spec, extra = {}) => ({ id: '1-0', slot: 0, difficulty: 3, difficulty_cap_max: 10, spec: { command: 'defeat', location: 'any', ...spec }, ...extra });

// The six assignments the Worker stored for rotation 20790 before the catalogue was checked (build/logs/alienation_295.log):
// only the first has the `extra` field the game's screen reads without a guard.
const ROTATION_20790 = [
  { id: '20790-0', slot: 0, difficulty: 4, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'any', weapon: 'secondary', location: 'any', amount: 30, extra: 'without_dying' } },
  { id: '20790-1', slot: 1, difficulty: 7, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'turret_minigun', weapon: 'heavy', location: 'any', amount: 50 } },
  { id: '20790-2', slot: 2, difficulty: 2, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'any', weapon: 'primary', location: 'any', amount: 20 } },
  { id: '20790-3', slot: 3, difficulty: 2, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'blob_big_revenge_bullet', weapon: 'any', location: 'any', amount: 20 } },
  { id: '20790-4', slot: 4, difficulty: 8, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'any', weapon: 'heavy', location: 'any', amount: 75 } },
  { id: '20790-5', slot: 5, difficulty: 8, difficulty_cap_max: 10, spec: { command: 'defeat', objective: 'popcorn_insect_phasing', weapon: 'secondary', location: 'any', amount: 75 } },
];

function storeLegacy(env, day, entries) {
  env.host.sql.run('INSERT INTO unx_bounty_rotations (day, created, entries) VALUES (?, ?, ?)', day, env.clock.now, JSON.stringify(entries));
}

test('the assignment list is the recovered shape: six complete entries with the fields the scripts read', () => {
  const env = makeLobby();
  const r = get(signIn(env));
  assert.equal(r.status, 'ok');
  assert.equal(r.result.length, BOUNTY_ROTATION.size);
  assert.match(r.note, new RegExp(`^served 6 assignments of rotation -?\\d+, catalogue ${CATALOGUE_VERSION}: .*; all valid$`));
  for (const [i, b] of r.result.entries()) {
    assert.deepEqual(Object.keys(b).sort(), ['difficulty', 'difficulty_cap_max', 'expires_at', 'id', 'slot', 'spec']);
    assert.deepEqual(Object.keys(b.spec).sort(), ['amount', 'command', 'extra', 'location', 'objective', 'weapon']);
    assert.equal(b.slot, i);
    assert.equal(typeof b.spec.extra, 'string', 'the game reads spec.extra without a guard');
    assert.equal(checkEntry(withoutExpiry(b)), null);
  }
  assert.equal(new Set(r.result.map((b) => b.id)).size, 6);
});

test('every template with every amount and extra it offers is a complete, valid definition', () => {
  assert.ok(TEMPLATES.length >= 28);
  assert.ok(!WEAPON_CLASSES.includes('heavy') && EXTRAS.includes('none') && EXTRAS.includes('without_dying'));
  const keys = new Set();
  let checked = 0;
  for (const t of TEMPLATES) {
    assert.ok(t.objective === 'any' || ENEMIES.includes(t.objective));
    assert.ok(WEAPON_CLASSES.includes(t.weapon));
    assert.ok(!keys.has(`${t.objective}/${t.weapon}`), 'no template twice');
    keys.add(`${t.objective}/${t.weapon}`);
    for (const amount of t.amounts) {
      for (const extra of EXTRAS) {
        const problem = checkEntry(entry({ objective: t.objective, weapon: t.weapon, amount, extra }));
        if (extra === 'without_dying' && amount > WITHOUT_DYING_MAX_AMOUNT) assert.ok(problem, `${t.objective}/${t.weapon} x${amount} dying rule`);
        else assert.equal(problem, null, `${t.objective}/${t.weapon} x${amount} ${extra}`);
        checked++;
      }
    }
  }
  assert.ok(checked > 200);
});

test('the checker names what the game cannot show', () => {
  const ok = { objective: 'any', weapon: 'primary', amount: 20, extra: 'none' };
  assert.equal(checkEntry(entry(ok)), null);
  const { extra, ...noExtra } = ok;
  assert.equal(checkEntry(entry(noExtra)), 'extra missing');
  assert.match(checkEntry(entry({ ...ok, extra: null })), /^extra null/);
  assert.match(checkEntry(entry({ ...ok, weapon: 'heavy' })), /heavy is not in the catalogue/);
  assert.match(checkEntry(entry({ ...ok, objective: 'arch_vile' })), /arch_vile\/primary is not in the catalogue/);
  assert.match(checkEntry(entry({ ...ok, objective: 'popcorn_insect_phasing' })), /not in the catalogue/);
  assert.match(checkEntry(entry({ ...ok, amount: 21 })), /amount 21/);
  assert.match(checkEntry(entry({ ...ok, location: 'story_1' })), /^location/);
  assert.match(checkEntry(entry({ ...ok, command: 'collect' })), /^command/);
  assert.match(checkEntry(entry({ ...ok, extra: 'without_dying', amount: 75 })), /without_dying above/);
  assert.match(checkEntry(entry(ok, { difficulty_cap_max: 0 })), /difficulty_cap_max/);
  assert.match(checkEntry(entry(ok, { id: 7 })), /id is not a string/);
  assert.match(checkEntry(entry(ok, { slot: 6 })), /slot/);
  assert.match(checkEntry(entry(ok, { slot_name: 'x' })), /^fields/);
  assert.equal(checkEntry(null), 'not an object');
});

test('a rotation is made once per day, kept, the same for everyone and changes at the next day', () => {
  const env = makeLobby();
  const a = signIn(env, 'Alpha');
  const first = get(a).result;
  const b = env.connect('198.51.100.10');
  b.hello({ name: 'Bravo' });
  assert.deepEqual(get(b).result, first, 'every player sees the same assignments');
  env.advance(3600_000);
  assert.deepEqual(get(a).result, first, 'a later request of the same day does not rotate');
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 1);
  assert.equal(first[0].expires_at, new Date((rotationDay(env.clock.now - 3600_000) + 1) * DAY).toISOString());
  env.advance(DAY);
  const next = get(a).result;
  assert.notDeepEqual(next.map((x) => x.id), first.map((x) => x.id));
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 2);
  const counters = env.lobby.unx.rankings.summary().counters;
  assert.equal(counters.bounties_rotated.today, 1);
  assert.ok(counters.bounties_served.month >= 4);
  assert.ok(!counters.bounties_repaired || counters.bounties_repaired.today === 0, 'nothing of a current rotation needs repair');
});

test('an issued rotation survives a restart, carries the catalogue version and the dashboard reports it', () => {
  const env = makeLobby();
  const c = signIn(env);
  const first = get(c).result;
  const summary = env.lobby.unx.bounties.summary();
  assert.equal(summary.available, 6);
  assert.equal(summary.rotations_stored, 1);
  assert.equal(summary.catalogue, CATALOGUE_VERSION);
  assert.equal(summary.stored_catalogue, CATALOGUE_VERSION);
  assert.match(summary.next_rotation, /T00:00:00\.000Z$/);
  assert.deepEqual(makeRotation(rotationDay(env.clock.now)).map((e) => e.id), first.map((e) => e.id));
  assert.deepEqual(makeRotation(rotationDay(env.clock.now)), first.map(withoutExpiry), 'the stored rotation is the generated one');
});

test('assignments need a signed-in account', () => {
  const env = makeLobby();
  const c = env.connect('198.51.100.9');
  assert.notEqual(c.call('unx.request', { req: 'getBounties' }).status, 'ok');
});

test('every daily rotation of a year is six distinct, valid, early-game assignments with stable ids', () => {
  const day = rotationDay(Date.parse('2026-12-02T12:00:00Z'));
  const seenTemplates = new Set();
  for (let d = day; d < day + 365; d++) {
    const entries = makeRotation(d);
    assert.equal(entries.length, BOUNTY_ROTATION.size);
    assert.deepEqual(makeRotation(d), entries, 'the same day always makes the same rotation');
    const templates = entries.map((e) => `${e.spec.objective}/${e.spec.weapon}`);
    assert.equal(new Set(templates).size, 6, `rotation ${d}: six distinct templates`);
    const named = entries.filter((e) => e.spec.objective !== 'any').map((e) => e.spec.objective);
    assert.equal(named.length, 3);
    assert.equal(new Set(named).size, 3, `rotation ${d}: three different enemies`);
    for (const [slot, e] of entries.entries()) {
      assert.equal(e.id, `${d}-${slot}`);
      assert.equal(e.slot, slot);
      assert.equal(checkEntry(e), null, `rotation ${d} slot ${slot}`);
      assert.equal(e.spec.objective === 'any', slot % 2 === 0);
      seenTemplates.add(templates[slot]);
    }
  }
  assert.ok(seenTemplates.size >= 24, 'a year shows most of the catalogue');
});

test('a rotation stored under the old catalogue is checked: valid entries and ids stay, invalid ones are made again', () => {
  const env = makeLobby();
  env.clock.now = 20790 * DAY + 5 * 3600_000;
  storeLegacy(env, 20790, ROTATION_20790);
  const c = signIn(env);
  const first = get(c);
  assert.equal(first.status, 'ok');
  assert.match(first.note, /rotation 20790, catalogue 2 \(rotation of an older catalogue checked\): .*; all valid; replaced 1 \(/);
  assert.deepEqual(first.result.map((e) => e.id), ROTATION_20790.map((e) => e.id), 'ids are the ones issued');
  assert.deepEqual(withoutExpiry(first.result[0]), ROTATION_20790[0], 'the entry that was valid is untouched');
  for (const e of first.result) assert.equal(checkEntry(withoutExpiry(e)), null);
  assert.equal(new Set(first.result.map((e) => `${e.spec.objective}/${e.spec.weapon}`)).size, 6);
  assert.equal(env.host.sql.get('SELECT catalogue FROM unx_bounty_rotations WHERE day = 20790').catalogue, CATALOGUE_VERSION);
  assert.equal(env.host.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n, 1, 'the rotation was not regenerated');

  const again = get(c);
  assert.deepEqual(again.result, first.result, 'the repair is kept, not made again');
  assert.doesNotMatch(again.note, /replaced|older/);
  assert.equal(env.lobby.unx.rankings.summary().counters.bounties_repaired.today, 5);
});

test('reconcile keeps every valid stored entry as issued, whatever else is wrong', () => {
  const day = 20790;
  const generated = makeRotation(day);
  const stored = generated.map((e) => structuredClone(e));
  delete stored[3].spec.extra;
  stored[4].spec.weapon = 'heavy';
  stored.splice(5, 1);
  const { entries, repaired } = reconcile(day, stored);
  assert.deepEqual(repaired.map((r) => r.slot), [3, 4, 5]);
  assert.deepEqual(repaired.map((r) => r.reason), ['extra missing', 'any/heavy is not in the catalogue', 'missing']);
  for (const slot of [0, 1, 2]) assert.deepEqual(entries[slot], generated[slot]);
  for (const slot of [3, 4, 5]) assert.equal(entries[slot].id, `${day}-${slot}`);
  assert.deepEqual(reconcile(day, entries).repaired, []);
  assert.equal(new Set(entries.map((e) => `${e.spec.objective}/${e.spec.weapon}`)).size, 6);
  assert.deepEqual(reconcile(day, 'garbage').entries, generated);
});

test('an unreadable stored rotation is made again under the same ids', () => {
  const env = makeLobby();
  const day = rotationDay(env.clock.now);
  env.host.sql.run('INSERT INTO unx_bounty_rotations (day, created, entries) VALUES (?, ?, ?)', day, env.clock.now, '{not json');
  const r = get(signIn(env));
  assert.deepEqual(r.result.map(withoutExpiry), makeRotation(day));
});

test('the answer is plain JSON and expires_at is the RFC 3339 time the game parses for its countdown', () => {
  const env = makeLobby();
  const reply = get(signIn(env));
  assert.deepEqual(JSON.parse(JSON.stringify(reply)), reply);
  for (const b of reply.result) {
    assert.match(b.expires_at, /^\d{4}-\d\d-\d\dT00:00:00\.000Z$/);
    assert.ok(Date.parse(b.expires_at) > env.clock.now && Date.parse(b.expires_at) - env.clock.now <= DAY);
    assert.ok(Object.values(b.spec).every((v) => v !== null), 'a null would make the client refuse the whole answer');
  }
});
