// UNX assignments (the game's "bounties"). The original server only answered `getBounties` with the list the player may
// take; taking, abandoning, progress and claiming are done by the game's own scripts and save (docs/UNX.md), so the Worker
// owns the rotation alone. The catalogue below is a replacement: the original one lived on the discontinued server.

const DAY_MS = 86_400_000;
export const BOUNTY_ROTATION = { size: 6, periodMs: DAY_MS };

// Vocabularies the game's scripts understand (Bounties screen: objective icons, weapon classes, the extra condition).
export const ENEMIES = ['bombcorn_volatile', 'turret', 'blob_big', 'creeper', 'pewpew_2', 'shooter', 'shooter_sniper', 'arch_vile',
  'pewpew_homing', 'scout', 'blob_exploding', 'xenohuman_phasing', 'xenohuman', 'mortar_flower', 'turret_minigun',
  'popcorn_insect_phasing', 'popcorn_insect', 'alien_spawner', 'brute', 'creeper_melee', 'shooter_flame', 'shooter_strong',
  'pewpew', 'bombcorn', 'blob_ball', 'brute2', 'blob_big_revenge_bullet'];
export const WEAPON_CLASSES = ['any', 'primary', 'secondary', 'heavy'];
const AMOUNTS = [15, 20, 30, 40, 50, 75, 100];
const DIFFICULTY_CAP = 10;

export const BOUNTIES_MIGRATION = [
  `CREATE TABLE IF NOT EXISTS unx_bounty_rotations (day INTEGER PRIMARY KEY, created INTEGER NOT NULL, entries TEXT NOT NULL)`,
];

const iso = (ms) => new Date(ms).toISOString();
export const rotationDay = (ms) => Math.floor(ms / BOUNTY_ROTATION.periodMs);

// Small deterministic generator so a rotation can be explained from its day alone.
function generator(seed) {
  let s = (seed ^ 0x9e3779b9) >>> 0;
  return (n) => {
    s = (Math.imul(s ^ (s >>> 15), 0x2c1b3c6d) + 0x297a2d39) >>> 0;
    s = (s ^ (s >>> 12)) >>> 0;
    return s % n;
  };
}

export function makeRotation(day) {
  const next = generator(day);
  const entries = [];
  for (let slot = 0; slot < BOUNTY_ROTATION.size; slot++) {
    const named = slot % 2 === 1;
    const amountIndex = next(AMOUNTS.length);
    entries.push({
      id: `${day}-${slot}`,
      slot,
      difficulty: 1 + Math.floor((amountIndex * (DIFFICULTY_CAP - 1)) / (AMOUNTS.length - 1)),
      difficulty_cap_max: DIFFICULTY_CAP,
      spec: {
        command: 'defeat',
        objective: named ? ENEMIES[next(ENEMIES.length)] : 'any',
        weapon: WEAPON_CLASSES[next(WEAPON_CLASSES.length)],
        location: 'any',
        amount: AMOUNTS[amountIndex],
        ...(next(4) === 0 ? { extra: 'without_dying' } : {}),
      },
    });
  }
  return entries;
}

export class Bounties {
  constructor(sql, now, count) {
    this.sql = sql;
    this.now = now;
    this.count = count;
  }

  // The rotation of the current period, made once and kept: a later change of the catalogue never alters what was issued.
  current() {
    const now = this.now();
    const day = rotationDay(now);
    let row = this.sql.get('SELECT entries FROM unx_bounty_rotations WHERE day = ?', day);
    if (!row) {
      this.sql.run('INSERT OR IGNORE INTO unx_bounty_rotations (day, created, entries) VALUES (?, ?, ?)',
        day, now, JSON.stringify(makeRotation(day)));
      row = this.sql.get('SELECT entries FROM unx_bounty_rotations WHERE day = ?', day);
      this.count('bounties_rotated');
    }
    const expires = iso((day + 1) * BOUNTY_ROTATION.periodMs);
    return JSON.parse(row.entries).map((e) => ({ ...e, expires_at: expires }));
  }

  get() {
    const result = this.current();
    this.count('bounties_served');
    return { status: 'ok', result, note: `served ${result.length} assignments of rotation ${rotationDay(this.now())}` };
  }

  summary() {
    const now = this.now();
    const day = rotationDay(now);
    const stored = this.sql.get('SELECT entries FROM unx_bounty_rotations WHERE day = ?', day);
    return {
      rotation: day,
      rotated_at: stored ? this.sql.get('SELECT created FROM unx_bounty_rotations WHERE day = ?', day).created : null,
      next_rotation: iso((day + 1) * BOUNTY_ROTATION.periodMs),
      available: stored ? JSON.parse(stored.entries).length : 0,
      rotations_stored: this.sql.get('SELECT COUNT(*) AS n FROM unx_bounty_rotations').n,
    };
  }
}
