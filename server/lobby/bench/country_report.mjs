// The country statistics on the Worker of 0.3.0 (before) and on this one (after), with made-up missions in memory:
//   node --no-warnings bench/country_report.mjs [missions,...]             times, statements and memory with node:sqlite
//   node --no-warnings bench/country_report.mjs --rows <workerd program> [missions,...]
//                                               rows read and written, as a Durable Object is billed, on a local workerd
// Every subscriber asks once a minute, and 20 missions finish in each minute. Both must answer the same figures.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { cpSync, mkdirSync, readdirSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:net';
import { join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { serialize } from 'node:v8';

import { makeTestDirectory } from '../../../tests/support/test_temp_dir.mjs';
import { sqliteStore } from '../local/host.js';
import { Lobby } from '../src/lobby.js';
import { Rankings } from '../src/rankings.js';
import { releasedWorker } from '../test/support/released_worker.js';
import { fill, play } from './country_data.js';

const VOLUMES = [2_000, 10_000, 50_000, 100_000, 400_000, 1_000_000];
const SUBSCRIBERS = [1, 10, 50, 100];
const MISSIONS_A_MINUTE = 20;
const OLD_ASKED = 2; // subscribers of the old Worker measured with a large history
const MINUTE = 60_000;
const work = makeTestDirectory(fileURLToPath(new URL('../../../', import.meta.url)), 'alienation-bench');
process.on('exit', () => work.remove());

const args = process.argv.slice(2);
const workerd = args[0] === '--rows' ? args.splice(0, 2)[1] : null;
const volumes = args.length ? args[0].split(',').map(Number) : VOLUMES;
assert.ok(volumes.every((n) => Number.isInteger(n) && n >= 1000 && n <= 1_000_000), 'volumes of 1000 to 1000000 missions');
await releasedWorker(work.path);
const { Rankings: Released } = await import(pathToFileURL(join(work.path, 'src/rankings.js')).href);

function database(missions) {
  const sql = sqliteStore();
  new Lobby({ sql, sockets: () => [], now: () => 0, setAlarm: () => {}, log: (text) => { throw new Error(text); } });
  fill(sql, missions);
  const counts = { reads: 0, writes: 0 };
  const counted = { ...sql,
    all: (...a) => { counts.reads += 1; return sql.all(...a); },
    get: (...a) => { counts.reads += 1; return sql.get(...a); },
    run: (...a) => { counts.writes += 1; return sql.run(...a); } };
  return { sql, counted, counts, clock: { now: 1_700_000_000_000 }, played: 0 };
}

const timed = (samples, ask) => {
  const began = performance.now();
  const answer = ask();
  samples.push(performance.now() - began);
  return answer;
};
const answerOf = (rankings) => JSON.stringify(rankings.countryReport());
const at = (sorted, share) => sorted[Math.min(sorted.length - 1, Math.ceil(share * sorted.length) - 1)];
function figures(samples) {
  const sorted = [...samples].sort((a, b) => a - b);
  return { mean: samples.reduce((a, b) => a + b, 0) / samples.length, median: at(sorted, 0.5), p95: at(sorted, 0.95), p99: at(sorted, 0.99) };
}

// `minutes` of `subscribers`, spread evenly over each minute with the missions between them.
function watch(db, rankings, missions, subscribers, minutes) {
  const samples = [];
  const before = { ...db.counts };
  for (let i = 0; i < subscribers * minutes; i++) {
    db.clock.now += MINUTE / subscribers;
    const due = Math.floor(((i + 1) * MISSIONS_A_MINUTE) / subscribers) - Math.floor((i * MISSIONS_A_MINUTE) / subscribers);
    for (let m = 0; m < due; m++) play(db.sql, missions, db.played++);
    timed(samples, () => answerOf(rankings));
  }
  const a_minute = (kind) => (db.counts[kind] - before[kind]) / minutes;
  return { ...figures(samples), minute: samples.reduce((a, b) => a + b, 0) / minutes, reads: a_minute('reads'), writes: a_minute('writes') };
}

const ms = (n) => (n < 10 ? n.toFixed(3) : n.toFixed(1));
const line = (cells, widths) => console.log(cells.map((c, i) => String(c).padStart(widths[i])).join('  '));

function times() {
  const table = [];
  console.log(`Node.js ${process.version}, ${process.platform}. Milliseconds; "first" makes the sums, "restart" is the first report of a new object.\n`);
  const widths = [9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9];
  line(['missions', 'worker', 'first', 'restart', 'mean', 'median', 'p95', 'p99', 'memory B', 'table KiB', 'faster'], widths);
  for (const missions of volumes) {
    const db = database(missions);
    const now = () => db.clock.now;
    const old = new Released(db.counted, now);
    const [first, restart] = [[], []];
    const oldFirst = [];
    timed(oldFirst, () => answerOf(old));
    db.sql.run('DELETE FROM unx_country_snapshots');
    timed(first, () => answerOf(new Rankings(db.counted, now)));
    const rankings = new Rankings(db.counted, now);
    timed(restart, () => answerOf(rankings));
    // The old report costs every subscriber the same, so few are measured and multiplied. Ten minutes have one snapshot each.
    const before = watch(db, old, missions, missions >= 400_000 ? OLD_ASKED : 10, 10);
    before.minute /= missions >= 400_000 ? OLD_ASKED : 10;
    before.reads /= missions >= 400_000 ? OLD_ASKED : 10;
    const after = Object.fromEntries(SUBSCRIBERS.map((n) => [n, watch(db, rankings, missions, n, 10 * Math.max(1, Math.ceil(10 / n)))]));
    db.clock.now += 1000;
    assert.deepEqual(rankings.countryReport().current_stats, new Released(db.counted, now).countryReport().current_stats, `${missions} missions: other figures`);
    const held = serialize([rankings.countries.shown, rankings.countries.stale, rankings.snapshots]).length;
    const kept = db.sql.get("SELECT SUM(pgsize) AS n FROM dbstat WHERE name IN ('unx_country_players', 'sqlite_autoindex_unx_country_players_1')").n / 1024;
    const f = after[100];
    line([missions, 'before', ms(oldFirst[0]), ms(oldFirst[0]), ms(before.mean), ms(before.median), ms(before.p95), ms(before.p99), 0, 0, ''], widths);
    line(['', 'after', ms(first[0]), ms(restart[0]), ms(f.mean), ms(f.median), ms(f.p95), ms(f.p99), held, kept.toFixed(0), `${(100 * (1 - f.mean / before.mean)).toFixed(2)}%`], widths);
    table.push({ missions, before, after });
    db.sql.close();
  }
  console.log(`\nOne minute of every subscriber, ${MISSIONS_A_MINUTE} missions finished in it: milliseconds, statements that read and that write.\n`);
  const wide = [9, 12, 12, 12, 10, 12, 12, 12, 12];
  line(['missions', 'subscribers', 'ms before', 'ms after', 'less', 'reads before', 'reads after', 'writes before', 'writes after'], wide);
  for (const { missions, before, after } of table) {
    for (const n of SUBSCRIBERS) {
      line([missions, n, ms(before.minute * n), ms(after[n].minute), `${(100 * (1 - after[n].minute / (before.minute * n))).toFixed(2)}%`,
        Math.round(before.reads * n), after[n].reads.toFixed(0), before.writes.toFixed(1), after[n].writes.toFixed(1)], wide);
    }
  }
  console.log(`\n${table.length} volumes, the same figures before and after.`);
}

async function freePort() {
  const server = createServer().listen(0, '127.0.0.1');
  await once(server, 'listening');
  const { port } = server.address();
  server.close();
  return port;
}

// The same reports in a Durable Object of a local workerd, which says how many rows each statement read and wrote.
async function rows() {
  const folder = join(work.path, 'rows');
  mkdirSync(join(folder, 'disk'), { recursive: true });
  cpSync(fileURLToPath(new URL('../src', import.meta.url)), join(folder, 'now'), { recursive: true });
  cpSync(join(work.path, 'src'), join(folder, 'released'), { recursive: true });
  for (const file of ['country_data.js', 'country_rows_worker.js']) cpSync(fileURLToPath(new URL(file, import.meta.url)), join(folder, file));
  const modules = ['country_rows_worker.js', 'country_data.js', ...['now', 'released'].flatMap((part) => readdirSync(join(folder, part)).map((name) => `${part}/${name}`))];
  const port = await freePort();
  writeFileSync(join(folder, 'bench.capnp'), `using Workerd = import "/workerd/workerd.capnp";
const config :Workerd.Config = (
  services = [(name = "main", worker = .bench), (name = "disk", disk = (path = "disk", writable = true))],
  sockets = [(name = "http", address = "127.0.0.1:${port}", http = (), service = "main")]);
const bench :Workerd.Worker = (
  modules = [${modules.map((name) => `(name = "${name}", esModule = embed "${name}")`).join(', ')}],
  compatibilityDate = "2025-09-01",
  durableObjectNamespaces = [(className = "Bench", uniqueKey = "bench", enableSql = true)],
  durableObjectStorage = (localDisk = "disk"),
  bindings = [(name = "BENCH", durableObjectNamespace = "Bench")]);
`);
  const child = spawn(workerd, ['serve', 'bench.capnp'], { cwd: folder, stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
  let output = '';
  for (const stream of [child.stdout, child.stderr]) stream.on('data', (d) => { output += d; });
  const ended = once(child, 'exit');
  try {
    const widths = [9, 12, 12, 12, 12, 12, 12, 12, 12];
    console.log('Rows read by one report, and rows written by it where there are any, on workerd.\n');
    line(['missions', 'before', 'first', '(written)', 'restart', 'idle', 'new mission', '(written)', 'less'], widths);
    for (let tries = 0; !(await fetch(`http://127.0.0.1:${port}/`).catch(() => null)); tries++) {
      if (tries > 40 || child.exitCode !== null) throw new Error(`workerd did not answer\n${output.slice(-3000)}`);
      await new Promise((resolve) => { setTimeout(resolve, 250); });
    }
    for (const missions of volumes) {
      const answer = await fetch(`http://127.0.0.1:${port}/?missions=${missions}`, { signal: AbortSignal.timeout(280_000) });
      const text = await answer.text();
      assert.equal(answer.status, 200, `${text}\n${output.slice(-3000)}`);
      const r = JSON.parse(text);
      assert.equal(r.now, r.released, `${missions} missions: other figures`);
      line([missions, r.before.read, r.first.read, r.first.written, r.restart.read, r.idle.read, r.mission.read, r.mission.written, `${(100 * (1 - r.mission.read / r.before.read)).toFixed(2)}%`], widths);
    }
  } finally {
    child.kill();
    await ended;
  }
}

if (workerd) await rows();
else times();
