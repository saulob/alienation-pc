// The made-up history both parts of the country benchmark use: one account for every 50 missions, up to three characters
// each, 60 countries of very different sizes, one character in ten not verified and one account in twenty private.
export const COUNTRIES = Array.from({ length: 60 }, (_, i) => String.fromCharCode(97 + (i % 26), 97 + Math.floor(i / 26)));
export const accountsOf = (missions) => Math.max(20, Math.round(missions / 50));
const spread = (i) => ((i * 2654435761) % 4294967296) / 4294967296;
export const countryOf = (account) => COUNTRIES[Math.floor(60 * spread(account + 1) ** 3)];

export function fill(sql, missions) {
  const accounts = accountsOf(missions);
  sql.transaction(() => {
    for (let a = 0; a < accounts; a++) {
      const account = String(7_000_000 + a);
      sql.run(`INSERT INTO unx_players (account, country, statistics, character, first_login, last_login, logins) VALUES (?, ?, ?, 'hero-0', 0, 0, 1)`, account, countryOf(a), a % 20 ? 1 : 0);
      for (let c = 0; c < 3; c++) sql.run(`INSERT INTO unx_characters VALUES (?, ?, 'x', 'normal', 30, 1, ?, 0, 0)`, account, `hero-${c}`, (a + c) % 10 ? 0 : 4);
    }
    // Written into the text: a bound number is a float, and i / ? would be one too.
    sql.run(`WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i + 1 < ${missions})
      INSERT INTO unx_runs SELECT p.account, printf('%032x', i), 'hero-' || (i / ${accounts} % 3), p.country, 1000 + i % 5000000, i % 400, i / 5000, i
      FROM n JOIN unx_players p ON p.account = CAST(7000000 + i % ${accounts} AS TEXT)`);
  });
}

export function play(sql, missions, i) {
  const a = (i * 7919) % accountsOf(missions);
  sql.run('INSERT INTO unx_runs VALUES (?, ?, ?, ?, ?, 40, 0, 0)', String(7_000_000 + a), `${missions + i}`.padStart(32, 'f'), 'hero-0', countryOf(a), 123_456);
}
