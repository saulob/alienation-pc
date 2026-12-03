// UNX assignments (the game's "bounties"). The original server only answered `getBounties` with the list the player may
// take; taking, abandoning, progress and claiming are done by the game's own scripts and save (docs/UNX.md), so the Worker
// owns the rotation alone. The catalogue below is a replacement: the original one lived on the discontinued server.

const DAY_MS = 86_400_000;
export const BOUNTY_ROTATION = { size: 6, periodMs: DAY_MS };

// Raised whenever the catalogue changes: a rotation stored under an older version is checked again and only its invalid
// entries are replaced, so ids, and with them the assignments a player took, stay as issued.
export const CATALOGUE_VERSION = 2;

// Only what a character on its first missions can meet and own is offered; the screen knows 21 more enemies and the heavy,
// grenade, boomerang and mine weapon classes, but the scripts do not say when a player first has them.
export const ENEMIES = ['bombcorn', 'bombcorn_volatile', 'popcorn_insect', 'creeper', 'scout', 'shooter'];
export const WEAPON_CLASSES = ['any', 'primary', 'secondary', 'melee'];
// The screen and the progress tracking read `extra` without a guard: an entry without one shows no description and never
// counts a kill. Any string but `without_dying` means no extra.
export const EXTRAS = ['none', 'without_dying'];
export const WITHOUT_DYING_MAX_AMOUNT = 40;
const DIFFICULTY_CAP = 10;

const AMOUNTS = {
  any: { any: [20, 30, 40, 50, 75, 100], primary: [20, 30, 40, 50, 75], secondary: [15, 20, 30, 40, 50], melee: [10, 15, 20, 25, 30] },
  named: { any: [10, 15, 20, 30, 40, 50], primary: [10, 15, 20, 30, 40], secondary: [10, 15, 20, 30], melee: [5, 10, 15, 20] },
};

// Every objective and weapon pair has its own description text in the scripts (defeat_any_aliens or defeat_named_aliens,
// with _melee or _weapon for a weapon) and its own progress test; tests/unx_static_tests.py checks them in each build.
export const TEMPLATES = [
  ...WEAPON_CLASSES.map((weapon) => ({ group: 'any', objective: 'any', weapon, amounts: AMOUNTS.any[weapon] })),
  ...ENEMIES.flatMap((objective) => WEAPON_CLASSES.map((weapon) => ({ group: 'named', objective, weapon, amounts: AMOUNTS.named[weapon] }))),
];

export const BOUNTIES_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_bounty_rotations (day INTEGER PRIMARY KEY, created INTEGER NOT NULL, entries TEXT NOT NULL)`,
];
export const BOUNTIES_CATALOGUE_MIGRATION = [
  `ALTER TABLE unx_bounty_rotations ADD COLUMN catalogue INTEGER NOT NULL DEFAULT 1`,
];

const ENTRY_KEYS = ['difficulty', 'difficulty_cap_max', 'id', 'slot', 'spec'];
const SPEC_KEYS = ['amount', 'command', 'extra', 'location', 'objective', 'weapon'];

const iso = (ms) => new Date(ms).toISOString();
export const rotationDay = (ms) => Math.floor(ms / BOUNTY_ROTATION.periodMs);
const sameKeys = (value, keys) => JSON.stringify(Object.keys(value).sort()) === JSON.stringify(keys);

// Small deterministic generator so an entry can be explained from its day and slot alone.
function generator(seed) {
  let s = (seed ^ 0x9e3779b9) >>> 0;
  return (n) => {
    s = (Math.imul(s ^ (s >>> 15), 0x2c1b3c6d) + 0x297a2d39) >>> 0;
    s = (s ^ (s >>> 12)) >>> 0;
    return s % n;
  };
}

const templateOf = (spec) => TEMPLATES.find((t) => t.objective === spec.objective && t.weapon === spec.weapon);
const templateKey = (spec) => `${spec.objective}/${spec.weapon}`;

// null when the game can show, take, track and claim the entry; otherwise why not.
export function checkEntry(entry) {
  if (!entry || typeof entry !== 'object' || Array.isArray(entry)) return 'not an object';
  if (!sameKeys(entry, ENTRY_KEYS)) return `fields ${Object.keys(entry).sort().join(',')}`;
  if (typeof entry.id !== 'string' || !entry.id) return 'id is not a string';
  if (!Number.isInteger(entry.slot) || entry.slot < 0 || entry.slot >= BOUNTY_ROTATION.size) return 'slot out of range';
  if (!Number.isInteger(entry.difficulty_cap_max) || entry.difficulty_cap_max <= 0) return 'difficulty_cap_max is not positive';
  if (!Number.isInteger(entry.difficulty) || entry.difficulty < 1 || entry.difficulty > entry.difficulty_cap_max) return 'difficulty out of range';
  const spec = entry.spec;
  if (!spec || typeof spec !== 'object' || Array.isArray(spec)) return 'no spec';
  if (spec.extra === undefined) return 'extra missing';
  if (!sameKeys(spec, SPEC_KEYS)) return `spec fields ${Object.keys(spec).sort().join(',')}`;
  if (spec.command !== 'defeat') return `command ${spec.command}`;
  if (spec.location !== 'any') return `location ${spec.location}`;
  if (!EXTRAS.includes(spec.extra)) return `extra ${spec.extra}`;
  const template = templateOf(spec);
  if (!template) return `${templateKey(spec)} is not in the catalogue`;
  if (!template.amounts.includes(spec.amount)) return `amount ${spec.amount} is not offered for ${templateKey(spec)}`;
  if (spec.extra === 'without_dying' && spec.amount > WITHOUT_DYING_MAX_AMOUNT) return `without_dying above ${WITHOUT_DYING_MAX_AMOUNT}`;
  return null;
}

// Even slots are "any enemy", odd slots name one; `taken` holds what the other slots of the day already use.
function makeEntry(day, slot, taken) {
  const next = generator(day * 16 + slot + 1);
  const group = TEMPLATES.filter((t) => t.group === (slot % 2 === 1 ? 'named' : 'any'));
  const first = next(group.length);
  let template = group[first];
  for (let i = 0; i < group.length; i++) {
    const candidate = group[(first + i) % group.length];
    const free = !taken.has(`${candidate.objective}/${candidate.weapon}`) && (candidate.group === 'any' || !taken.has(`enemy:${candidate.objective}`));
    if (free) {
      template = candidate;
      break;
    }
  }
  const amountIndex = next(template.amounts.length);
  const amount = template.amounts[amountIndex];
  const withoutDying = amount <= WITHOUT_DYING_MAX_AMOUNT && next(4) === 0;
  taken.add(`${template.objective}/${template.weapon}`);
  if (template.group === 'named') taken.add(`enemy:${template.objective}`);
  return {
    id: `${day}-${slot}`,
    slot,
    difficulty: 1 + Math.round((amountIndex * (DIFFICULTY_CAP - 1)) / Math.max(1, template.amounts.length - 1)),
    difficulty_cap_max: DIFFICULTY_CAP,
    spec: {
      command: 'defeat',
      objective: template.objective,
      weapon: template.weapon,
      location: 'any',
      amount,
      extra: withoutDying ? 'without_dying' : 'none',
    },
  };
}

export function makeRotation(day) {
  const taken = new Set();
  return Array.from({ length: BOUNTY_ROTATION.size }, (_, slot) => makeEntry(day, slot, taken));
}

// What the stored entries of a day become: each valid one stays as issued, each invalid one is made again for its slot.
export function reconcile(day, stored) {
  const kept = Array.isArray(stored) ? stored : [];
  const entries = Array.from({ length: BOUNTY_ROTATION.size }, (_, slot) => kept.find((e) => e && e.slot === slot));
  const reasons = entries.map((e) => (e === undefined ? 'missing' : checkEntry(e)));
  const taken = new Set();
  entries.forEach((e, slot) => {
    if (reasons[slot] !== null) return;
    taken.add(templateKey(e.spec));
    if (e.spec.objective !== 'any') taken.add(`enemy:${e.spec.objective}`);
  });
  const repaired = [];
  const result = entries.map((e, slot) => {
    if (reasons[slot] === null) return e;
    repaired.push({ slot, reason: reasons[slot] });
    return makeEntry(day, slot, taken);
  });
  return { entries: result, repaired };
}

const describe = (e) => {
  const s = e.spec;
  return `${e.slot} ${s.objective}/${s.weapon}/${s.location} x${s.amount}${s.extra === 'none' ? '' : ` ${s.extra}`}`;
};

export class Bounties {
  constructor(sql, now, count) {
    this.sql = sql;
    this.now = now;
    this.count = count;
  }

  // The rotation of the current period, made once and kept. A later change of the catalogue replaces only the entries it
  // cannot serve; the others, and every id, stay as issued.
  current() {
    const now = this.now();
    return this.stored(now, rotationDay(now), iso((rotationDay(now) + 1) * BOUNTY_ROTATION.periodMs));
  }

  stored(now, day, expires) {
    let row = this.sql.get('SELECT entries, catalogue FROM unx_bounty_rotations WHERE day = ?', day);
    let repaired = [];
    if (!row) {
      this.sql.run('INSERT OR IGNORE INTO unx_bounty_rotations (day, created, entries, catalogue) VALUES (?, ?, ?, ?)',
        day, now, JSON.stringify(makeRotation(day)), CATALOGUE_VERSION);
      row = this.sql.get('SELECT entries, catalogue FROM unx_bounty_rotations WHERE day = ?', day);
      this.count('bounties_rotated');
    }
    let stored;
    try {
      stored = JSON.parse(row.entries);
    } catch {
      stored = [];
    }
    const checked = reconcile(day, stored);
    if (checked.repaired.length || row.catalogue !== CATALOGUE_VERSION) {
      this.sql.run('UPDATE unx_bounty_rotations SET entries = ?, catalogue = ? WHERE day = ?', JSON.stringify(checked.entries), CATALOGUE_VERSION, day);
      if (checked.repaired.length) this.count('bounties_repaired', checked.repaired.length);
      repaired = checked.repaired;
    }
    const problems = checked.entries.flatMap((e) => { const why = checkEntry(e); return why ? [`${e.slot} (${why})`] : []; });
    return { day, repaired, problems, upgraded: row.catalogue !== CATALOGUE_VERSION, entries: checked.entries.map((e) => ({ ...e, expires_at: expires })) };
  }

  get() {
    const { day, repaired, problems, upgraded, entries } = this.current();
    this.count('bounties_served');
    const fixed = repaired.length ? `; replaced ${repaired.map((r) => `${r.slot} (${r.reason})`).join(', ')}` : '';
    const from = upgraded ? ' (rotation of an older catalogue checked)' : '';
    const note = `served ${entries.length} assignments of rotation ${day}, catalogue ${CATALOGUE_VERSION}${from}: ${entries.map(describe).join('; ')}; ${problems.length ? `INVALID ${problems.join(', ')}` : 'all valid'}${fixed}`;
    return { status: 'ok', result: entries, now: this.now(), note };
  }

  summary() {
    const now = this.now();
    const day = rotationDay(now);
    const stored = this.sql.get('SELECT entries, created, catalogue FROM unx_bounty_rotations WHERE day = ?', day);
    return {
      rotation: day,
      catalogue: CATALOGUE_VERSION,
      stored_catalogue: stored ? stored.catalogue : null,
      rotated_at: stored ? stored.created : null,
      next_rotation: iso((day + 1) * BOUNTY_ROTATION.periodMs),
      available: stored ? JSON.parse(stored.entries).length : 0,
      rotations_stored: this.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n,
    };
  }
}
