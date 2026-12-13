// The Worker's bug report tables on real workerd (Durable Object SQLite, through the Wrangler already installed): reports
// filed by the Worker from before Lote 11 (commit 3a255ef) are read, answered and kept by this one, across restarts.
//   node tests/worker_do_migration_tests.mjs <path to wrangler/bin/wrangler.js>
// Everything runs from copies in a new temporary folder: `wrangler dev --local` with its state, logs, registry and
// configuration there, on loopback ports, with a token made for this run. Nothing is deployed and no account is used.
import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { makeTestDirectory } from './support/test_temp_dir.mjs';

const OLD_WORKER = '3a255ef';
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const wranglerJs = process.argv[2];
let checks = 0;
const check = (ok, what) => {
  checks++;
  assert.ok(ok, what);
};

const { path: work, remove: removeWork } = makeTestDirectory(repo, 'aln-worker-do');

function gitShow(spec) {
  return execFileSync('git', ['-C', repo, 'show', spec], { maxBuffer: 16 * 1024 * 1024 });
}

// The Worker at `commit` (or the working tree) as a project folder of its own.
function workerCopy(name, commit) {
  const dir = path.join(work, name);
  const files = commit
    ? execFileSync('git', ['-C', repo, 'ls-tree', '-r', '--name-only', commit, 'server/lobby/src', 'server/lobby/wrangler.toml'],
      { encoding: 'utf8' }).split('\n').filter(Boolean)
    : ['server/lobby/wrangler.toml', ...fs.readdirSync(path.join(repo, 'server/lobby/src')).map((f) => `server/lobby/src/${f}`)];
  for (const file of files) {
    const target = path.join(dir, path.relative('server/lobby', file));
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, commit ? gitShow(`${commit}:${file}`) : fs.readFileSync(path.join(repo, file)));
  }
  return dir;
}

const freePort = () => new Promise((resolve) => {
  const server = net.createServer().listen(0, '127.0.0.1', () => {
    const { port } = server.address();
    server.close(() => resolve(port));
  });
});

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const token = randomBytes(24).toString('hex');
const state = path.join(work, 'state');
const isolated = {
  XDG_CONFIG_HOME: path.join(work, 'config'),
  WRANGLER_LOG_PATH: path.join(work, 'logs'),
  WRANGLER_REGISTRY_PATH: path.join(work, 'registry'),
  WRANGLER_SEND_METRICS: 'false',
  CLOUDFLARE_API_TOKEN: '',
  CLOUDFLARE_ACCOUNT_ID: '',
};

async function startWorker(dir) {
  const port = await freePort();
  const inspector = await freePort();
  const child = spawn(process.execPath, [wranglerJs, 'dev', '--local', '--ip', '127.0.0.1', '--port', String(port),
    '--inspector-port', String(inspector), '--persist-to', state, '--var', `ALN_DASHBOARD_TOKEN:${token}`,
    '--show-interactive-dev-session=false', '--log-level', 'warn'],
  { cwd: dir, env: { ...process.env, ...isolated }, stdio: ['ignore', 'pipe', 'pipe'], detached: process.platform !== 'win32',
    windowsHide: true });
  let output = '';
  child.stdout.on('data', (d) => { output += d; });
  child.stderr.on('data', (d) => { output += d; });
  const base = `http://127.0.0.1:${port}`;
  for (let i = 0; i < 240; i++) {
    if (child.exitCode !== null) break;
    try {
      const answer = await (await fetch(`${base}/`)).json();
      if (answer.service === 'alienation-lobby') return { child, base, ws: `ws://127.0.0.1:${port}/`, output: () => output };
    } catch {
      // Still starting.
    }
    await sleep(500);
  }
  await stopWorker({ child });
  throw new Error(`wrangler dev did not start:\n${output.slice(-4000)}`);
}

async function stopWorker({ child }) {
  if (child.exitCode !== null) return;
  const exited = new Promise((resolve) => child.once('exit', resolve));
  if (process.platform === 'win32') execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], { stdio: 'ignore' });
  else process.kill(-child.pid, 'SIGTERM');
  await Promise.race([exited, sleep(10000)]);
}

// One lobby socket: requests answered by sequence number.
async function lobbySocket(url) {
  const ws = new WebSocket(url);
  await new Promise((resolve, reject) => {
    ws.addEventListener('open', resolve, { once: true });
    ws.addEventListener('error', () => reject(new Error('socket failed')), { once: true });
  });
  let seq = 0;
  const waiting = new Map();
  ws.addEventListener('message', (event) => {
    const message = JSON.parse(event.data);
    waiting.get(message.re)?.(message);
  });
  return {
    call: (op, body = {}) => new Promise((resolve, reject) => {
      const id = ++seq;
      const timer = setTimeout(() => reject(new Error(`${op} timed out`)), 15000);
      waiting.set(id, (message) => {
        clearTimeout(timer);
        resolve(message);
      });
      ws.send(JSON.stringify({ op, seq: id, ...body }));
    }),
    close: () => ws.close(),
  };
}

async function call(worker, op, body) {
  const socket = await lobbySocket(worker.ws);
  try {
    return await socket.call(op, body);
  } finally {
    socket.close();
  }
}

async function fileReports(worker, account, descriptions) {
  const socket = await lobbySocket(worker.ws);
  try {
    const hello = await socket.call('hello', { proto: 1, game: 'Alienation', build: 'CUSA00062-1.00', account,
      secret: randomBytes(32).toString('hex'), name: 'Tester' });
    assert.equal(hello.code, 'ok', JSON.stringify(hello));
    const filed = [];
    for (const description of descriptions) {
      const answer = await socket.call('incident.file', { description, launcher_version: '0.1.1', game_build: 'CUSA00062 1.06',
        game_version: '1.06', cusa: 'CUSA00062', operating_system: 'Windows 11', log_file: 'alienation_001.log', log_clipped: 'no',
        log_text: `Runtime: ${description}\n` });
      assert.equal(answer.code, 'ok', JSON.stringify(answer));
      filed.push({ ticket: answer.ticket, receipt: answer.receipt });
    }
    return filed;
  } finally {
    socket.close();
  }
}

async function admin(worker, method, route, body) {
  const response = await fetch(`${worker.base}/admin/api/incidents${route}`, { method,
    headers: { Authorization: `Bearer ${token}`, 'Content-Type': 'application/json' }, body: body && JSON.stringify(body) });
  return { status: response.status, body: response.status === 200 ? await response.json() : null };
}

const claims = (reports) => ({ reports: reports.map(({ ticket, receipt }) => ({ ticket, receipt })) });

const PUBLIC = 0x04000000;
const BUILD = 'CUSA00062-1.06';

// A signed-in socket with a verified Normal character.
async function player(worker, who) {
  const socket = await lobbySocket(worker.ws);
  assert.equal((await socket.call('hello', { proto: 1, game: 'Alienation', build: BUILD, ...who })).code, 'ok');
  const login = await socket.call('unx.request', { req: 'login', build: BUILD,
    data: { character: { id: `113216523-2026-12-04T10:00:00.00Z-Player-${who.name}`, armor: 'x', level: 10, game_mode: 'normal' } },
    client: { country: 'br', statistics: true, integrity: 0 } });
  assert.equal(login.code, 'ok', JSON.stringify(login));
  return socket;
}

const identity = (account, name) => ({ account, name, secret: randomBytes(32).toString('hex') });
const score = async (socket, board) => (await socket.call('unx.request', { req: 'score.record', board, score: 5, info: '' })).result;
const description = (flags) => [[0x55, `02${flags}${'00'.repeat(0x6e)}`]];

async function invasion(worker, hostWho, guestWho) {
  const host = await player(worker, hostWho);
  const guest = await player(worker, guestWho);
  const made = await host.call('room.create', { world: 1, slots: 4, flags: PUBLIC, ints: [[0x4c, 10], [0x4f, 0]],
    bin_ext: description('02') });
  assert.equal(made.code, 'ok', JSON.stringify(made));
  const joined = await guest.call('room.join', { room: made.room.id, role: 'invader' });
  assert.equal(joined.code, 'ok', JSON.stringify(joined));
  // The request number of that join: hello and the login used the two before it.
  return { host, guest, room: made.room.id, seq: 3 };
}

const seated = async (socket, room) => (await socket.call('room.members', { room })).members.length;

// The real Wrangler configuration folder must look the same afterwards.
function snapshot(dir) {
  if (!fs.existsSync(dir)) return [];
  return fs.readdirSync(dir, { recursive: true }).sort().map((name) => {
    const stat = fs.statSync(path.join(dir, name));
    return `${name}|${stat.size}|${stat.mtimeMs}`;
  });
}
const userWranglerDir = process.platform === 'win32' ? path.join(process.env.APPDATA ?? '', 'xdg.config', '.wrangler')
  : path.join(process.env.XDG_CONFIG_HOME ?? path.join(os.homedir(), '.config'), '.wrangler');

async function main() {
  if (!wranglerJs || !fs.existsSync(wranglerJs)) throw new Error('usage: node tests/worker_do_migration_tests.mjs <wrangler/bin/wrangler.js>');
  const before = snapshot(userWranglerDir);
  const oldDir = workerCopy('old-worker', OLD_WORKER);
  const newDir = workerCopy('new-worker', null);
  check(!fs.readFileSync(path.join(oldDir, 'src/incidents.js'), 'utf8').includes('awaiting_player_test'), 'the old copy is the Worker before Lote 11');

  const players = { host: identity('7100001', 'RankHost'), guest: identity('7100002', 'RankGuest'),
    other: identity('7100003', 'RankOther'), leaver: identity('7100004', 'RankLeaver') };

  // Reports filed, answered by the developer and looked up on the Worker from before Lote 11.
  let worker = await startWorker(oldDir);
  let reports;
  let oldStatuses;
  let oldDetail;
  try {
    reports = [...await fileReports(worker, '7000001', ['First report', 'Second report']), ...await fileReports(worker, '7000002', ['Third'])];
    check((await admin(worker, 'POST', `/${reports[0].ticket}/status`, { status: 'investigating', player_message: 'Looking' })).status === 200,
      'the old Worker saves a status');
    check((await admin(worker, 'POST', `/${reports[1].ticket}/status`, { status: 'fixed', fixed_version: '0.1.1', player_message: '' })).status === 200,
      'the old Worker saves Fixed');
    oldStatuses = (await call(worker, 'incident.status', claims(reports))).reports;
    oldDetail = (await admin(worker, 'GET', `/${reports[0].ticket}`)).body;
    check(oldStatuses.length === 3 && oldDetail.log_text === 'Runtime: First report\n', 'the old Worker holds the three reports');
  } finally {
    await stopWorker(worker);
  }

  // The same Durable Object storage opened by this Worker: the tables gain their columns, nothing changes.
  worker = await startWorker(newDir);
  try {
    const statuses = (await call(worker, 'incident.status', claims(reports))).reports;
    check(JSON.stringify(statuses) === JSON.stringify(oldStatuses), 'every status reads exactly as the old Worker answered it');
    const detail = (await admin(worker, 'GET', `/${reports[0].ticket}`)).body;
    for (const [field, value] of Object.entries(oldDetail)) check(JSON.stringify(detail[field]) === JSON.stringify(value), `${field} is kept`);
    check(detail.player_feedback === '' && !('player_feedback_last' in detail), 'an old report has no answer');
    const list = (await admin(worker, 'GET', '')).body.incidents;
    check(list.length === 3 && list.every((r) => r.player_feedback === ''), 'the list holds the old reports with no answers');

    const asked = (await admin(worker, 'POST', `/${reports[0].ticket}/status`,
      { status: 'awaiting_player_test', player_message: 'Please try 0.2.0' })).body;
    check(asked.status === 'awaiting_player_test' && asked.player_feedback === 'pending' && asked.status_updated_at > statuses[0].status_updated_at,
      'an old report is asked to test with a newer revision');
    const answer = { ...reports[0], revision: asked.status_updated_at, launcher_version: '0.2.0', game_build: 'CUSA00062 1.06' };
    const accepted = await call(worker, 'incident.feedback', { ...answer, result: 'fixed' });
    check(accepted.code === 'ok' && accepted.test_feedback === 'fixed', 'its owner answers');
    check((await call(worker, 'incident.feedback', { ...answer, result: 'fixed' })).code === 'ok', 'the same answer again is a safe retry');
    check((await call(worker, 'incident.feedback', { ...answer, result: 'not_fixed' })).code === 'already_answered', 'the first answer is final');
    check((await call(worker, 'incident.feedback', { ...answer, revision: answer.revision - 1, result: 'fixed' })).code === 'stale_request',
      'an older revision is stale');
    check((await call(worker, 'incident.feedback', { ...answer, receipt: 'f'.repeat(64), result: 'fixed' })).code === 'not_found',
      'a wrong receipt opens nothing');
    reports.push(...await fileReports(worker, '7000003', ['Fourth, after the update']));

    // An announced invasion keeps its eligibility through a cancel; a join given up before that leaves nothing.
    const played = await invasion(worker, players.host, players.guest);
    check((await played.host.call('room.set_external', { room: played.room, bin_ext: description('06') })).code === 'ok',
      'the host announces its invader');
    check((await score(played.host, 13)).recorded === true, 'the Defense score is recorded');
    await played.guest.call('room.leave', { room: played.room, cancel: played.seq });
    check(await seated(played.host, played.room) === 1, 'the cancelled invader left the announced squad');
    check((await score(played.guest, 12)).recorded === true, 'the invader keeps its eligibility');
    const lost = await invasion(worker, players.other, players.leaver);
    lost.guest.close();
    const back = await player(worker, players.leaver);
    check((await back.call('room.leave', { room: lost.room, abandoned: lost.seq })).code === 'ok', 'the abandoned join is released');
    check(await seated(lost.host, lost.room) === 1, 'the abandoned invader holds no seat');
    check((await score(back, 12)).encounter === false && (await score(lost.host, 13)).encounter === false,
      'the abandoned join leaves no eligibility');
    for (const socket of [played.host, played.guest, lost.host, back]) socket.close();
  } finally {
    await stopWorker(worker);
  }

  // Started again: the migration finds its columns and changes nothing; the answer is still there.
  worker = await startWorker(newDir);
  try {
    const list = (await admin(worker, 'GET', '')).body.incidents;
    check(list.length === 4, 'all four reports are kept across restarts');
    const detail = (await admin(worker, 'GET', `/${reports[0].ticket}`)).body;
    check(detail.player_feedback === 'fixed' && detail.player_feedback_last.result === 'fixed' && detail.player_feedback_last.current,
      'the answer is kept across restarts');
    check(detail.log_text === oldDetail.log_text && detail.description === oldDetail.description, 'the old report itself is unchanged');
    const statuses = (await call(worker, 'incident.status', claims(reports))).reports;
    check(statuses.length === 4 && statuses[0].test_feedback === 'fixed' && statuses[1].status === 'fixed' && !('test_feedback' in statuses[1]),
      'statuses after the restart');
    check((await admin(worker, 'DELETE', `/${reports[0].ticket}`)).status === 200, 'an answered report is deleted');
    check((await call(worker, 'incident.status', claims(reports))).reports.length === 3, 'a deleted report is gone with its answer');
    check((await fetch(`${worker.base}/admin/api/incidents`)).status === 401, 'the admin API wants the token');
    for (const [who, board] of [[players.host, 13], [players.guest, 12]]) {
      const socket = await player(worker, who);
      check((await score(socket, board)).encounter !== false, `board ${board} eligibility is kept across restarts`);
      socket.close();
    }
    for (const [who, board] of [[players.other, 13], [players.leaver, 12]]) {
      const socket = await player(worker, who);
      check((await score(socket, board)).encounter === false, `board ${board} of the abandoned join stays closed`);
      socket.close();
    }
  } finally {
    await stopWorker(worker);
  }
  check(JSON.stringify(snapshot(userWranglerDir)) === JSON.stringify(before), 'the Wrangler configuration of this PC is untouched');
}

try {
  await main();
  console.log(`worker durable object tests passed (${checks} checks)`);
} catch (error) {
  console.log(`FAILED ${error.message}`);
  process.exitCode = 1;
} finally {
  removeWork();
}
