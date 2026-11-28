// ALN-ADMINNAV: the Bugs list layout and the return from a report to the exact place in the list it was opened from.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { ADMIN_CSS, ADMIN_HTML, ADMIN_JS } from '../src/admin_page.js';
import { handleAdmin } from '../src/admin.js';
import { makeLobby } from './harness.js';

const TOKEN = 'a-long-dashboard-token';
const ENV = { ALN_DASHBOARD_TOKEN: TOKEN };
const HOUR_MS = 3600 * 1000;
const TARGET = 'ALN-SWYMQ3';
const ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

// Page and list geometry in CSS pixels: the list viewport sits below the filters, the detail below the list.
const LAYOUT = { listTop: 600, listView: 300, header: 30, row: 30, listOverflowX: 400, detailGap: 40, detailHeight: 1500,
  below: 100, innerHeight: 500, pageOverflowX: 200 };
const DETAIL_TOP = LAYOUT.listTop + LAYOUT.listView + LAYOUT.detailGap;

const clamp = (v, max) => Math.max(0, Math.min(Number(v) || 0, max));

function adminSource(env) {
  return {
    summary: async () => env.lobby.metricsSummary(),
    history: async (days) => env.lobby.metricsHistory(days),
    incidents: async () => env.lobby.incidentList(),
    incident: async (ticket) => env.lobby.incidentForAdmin(ticket),
    incidentDump: async (ticket) => env.lobby.incidentDump(ticket),
    setIncidentStatus: async (ticket, change) => env.lobby.setIncidentStatus(ticket, change),
    deleteIncident: async (ticket) => env.lobby.deleteIncident(ticket),
  };
}

const adminRequest = (env, path, init) => handleAdmin(new Request(`https://alienation-lobby.example${path}`, init), ENV, adminSource(env));

const report = (fields = {}) => ({
  description: 'The game froze on the first boss.',
  launcher_version: '0.2.0',
  game_build: 'CUSA00062 1.06 Europe',
  game_version: '1.06',
  cusa: 'CUSA00062',
  operating_system: 'Windows 11 (build 26200)',
  log_file: 'alienation_042.log',
  log_clipped: 'no',
  log_text: 'Runtime: guest thread created\n',
  ...fields,
});

const ticketAt = (i) => `ALN-NAV${ALPHABET[i >> 5]}${ALPHABET[(i >> 0) & 31]}${ALPHABET[(i * 7) & 31]}`;

// Twenty reports one hour apart, newest first in the list; TARGET is the eighth row.
function seeded(count = 20, targetRow = 7) {
  const env = makeLobby();
  const tickets = [];
  for (let row = count - 1; row >= 0; row--) {
    const ticket = row === targetRow ? TARGET : ticketAt(row);
    const fields = { description: `Report on row ${row}`, launcher_version: row % 2 ? '0.2.0' : '0.1.1' };
    env.lobby.incidents.file(report(fields), ticket, 'a', 'b', env.clock.now + (count - row) * HOUR_MS);
    tickets[row] = ticket;
  }
  env.clock.now += (count + 1) * HOUR_MS;
  return { env, tickets };
}

function addNewer(env, count) {
  const added = [];
  for (let i = 0; i < count; i++) {
    const ticket = `ALN-NEW${ALPHABET[i]}22`;
    env.clock.now += HOUR_MS;
    env.lobby.incidents.file(report({ description: `Newer ${i}` }), ticket, 'a', 'b', env.clock.now);
    added.push(ticket);
  }
  return added;
}

function event() {
  return { clientX: 0, clientY: 0, defaultPrevented: false, preventDefault() { this.defaultPrevented = true; } };
}

async function adminPage(env, { stored = { 'aln-dashboard-token': TOKEN } } = {}) {
  const page = { active: null, requests: [] };
  class Node {
    constructor(tag) {
      Object.assign(this, { tag, children: [], listeners: {}, style: {}, className: '', hidden: false, value: '', ownText: '', attrs: {}, parent: null });
    }

    get firstChild() { return this.children[0] ?? null; }

    get lastChild() { return this.children.at(-1) ?? null; }

    get textContent() { return this.ownText + this.children.map((c) => c.textContent).join(''); }

    set textContent(text) {
      this.children = [];
      this.ownText = String(text);
    }

    appendChild(child) {
      child.parent = this;
      this.children.push(child);
      return child;
    }

    removeChild(child) {
      this.children = this.children.filter((c) => c !== child);
      child.parent = null;
      if (!this.children.length && this.onEmpty) this.onEmpty();
      return child;
    }

    setAttribute(name, value) { this.attrs[name] = String(value); }

    getAttribute(name) { return this.attrs[name] ?? null; }

    addEventListener(type, fn) { (this.listeners[type] ??= []).push(fn); }

    fire(type, e = event()) {
      for (const fn of this.listeners[type] ?? []) fn(e);
      return e;
    }

    click() { this.clicked = true; }

    focus() { page.active = this; }

    contains(node) { return node === this || this.children.some((c) => c.contains(node)); }

    getBoundingClientRect() { return { top: rectTop(this), left: 0 }; }

    scrollIntoView() {
      if (this === get('bug-detail')) win.scrollTo(win.scrollX, DETAIL_TOP);
    }

    find(predicate, found = []) {
      for (const child of this.children) {
        if (predicate(child)) found.push(child);
        child.find(predicate, found);
      }
      return found;
    }
  }

  const ids = new Map();
  const get = (id) => {
    if (!ids.has(id)) ids.set(id, new Node('div'));
    return ids.get(id);
  };
  for (const [, id] of ADMIN_HTML.matchAll(/id="([a-z-]+)"[^>]*\shidden/g)) get(id).hidden = true;
  get('range').value = '30';

  const tbody = () => get('bug-list').children.find((c) => c.tag === 'tbody');
  const rowCount = () => tbody()?.children.length ?? 0;
  const pageHeight = () => LAYOUT.listTop + LAYOUT.listView + LAYOUT.detailGap + (get('bug-detail').hidden ? 0 : LAYOUT.detailHeight) + LAYOUT.below;
  const win = {
    innerWidth: 1200,
    innerHeight: LAYOUT.innerHeight,
    rawX: 0,
    rawY: 0,
    get scrollX() { return clamp(this.rawX, LAYOUT.pageOverflowX); },
    get scrollY() { return clamp(this.rawY, pageHeight() - LAYOUT.innerHeight); },
    scrollTo(x, y) {
      this.rawX = clamp(x, LAYOUT.pageOverflowX);
      this.rawY = clamp(y, pageHeight() - LAYOUT.innerHeight);
    },
  };
  const list = get('bug-list-scroll');
  let rawTop = 0;
  let rawLeft = 0;
  Object.defineProperty(list, 'scrollTop', {
    get: () => clamp(rawTop, LAYOUT.header + rowCount() * LAYOUT.row - LAYOUT.listView),
    set: (v) => { rawTop = clamp(v, LAYOUT.header + rowCount() * LAYOUT.row - LAYOUT.listView); },
  });
  Object.defineProperty(list, 'scrollLeft', { get: () => clamp(rawLeft, LAYOUT.listOverflowX), set: (v) => { rawLeft = clamp(v, LAYOUT.listOverflowX); } });
  // A browser that lays out the emptied table clamps the list to the top: the worst case renderBugList must survive.
  get('bug-list').onEmpty = () => { rawTop = 0; rawLeft = 0; };

  function rectTop(node) {
    const listTop = LAYOUT.listTop - win.scrollY;
    if (node === list) return listTop;
    if (node.tag === 'tr' && node.parent?.tag === 'tbody' && node.parent.parent === get('bug-list')) {
      return listTop + LAYOUT.header + node.parent.children.indexOf(node) * LAYOUT.row - list.scrollTop;
    }
    return 0;
  }

  const document = {
    hidden: false,
    getElementById: get,
    createElement: (tag) => new Node(tag),
    createElementNS: (ns, tag) => new Node(tag),
    createTextNode: (text) => Object.assign(new Node('#text'), { ownText: text }),
    querySelectorAll: () => [],
    addEventListener: (type, fn) => { (documentListeners[type] ??= []).push(fn); },
  };
  const documentListeners = {};
  const store = new Map(Object.entries(stored));
  const storage = { getItem: (key) => store.get(key) ?? null, setItem: (key, value) => { store.set(key, String(value)); }, removeItem: (key) => { store.delete(key); } };
  const fetch = async (path, options) => {
    page.requests.push({ path, method: options.method, body: options.body, authorization: options.headers.Authorization });
    return adminRequest(env, path, { method: options.method, body: options.body, headers: options.headers });
  };
  const urls = { createObjectURL: () => 'blob:test', revokeObjectURL() {} };
  new Function('document', 'window', 'fetch', 'sessionStorage', 'setInterval', 'clearInterval', 'URL', 'navigator', ADMIN_JS)(
    document, win, fetch, storage, () => 0, () => {}, urls, {});
  const settle = async () => {
    for (let i = 0; i < 30; i++) await new Promise((resolve) => setImmediate(resolve));
  };
  await settle();
  return Object.assign(page, { get, settle, win, list, store, documentListeners });
}

const rows = (page) => page.get('bug-list').find((n) => n.tag === 'tbody')[0]?.children ?? [];
const shownTickets = (page) => rows(page).map((row) => row.children[0].textContent);
const rowOf = (page, ticket) => rows(page).find((row) => row.children[0].textContent === ticket);
const buttonOf = (page, ticket) => rowOf(page, ticket)?.children[0].children[0];
const viewportTop = (page, ticket) => rowOf(page, ticket).getBoundingClientRect().top;

async function bugsPage(env) {
  const page = await adminPage(env);
  page.get('tab-bugs').fire('click');
  await page.settle();
  return page;
}

// The user's place: page scrolled down and right, the list scrolled so TARGET is its fourth visible row, and sideways.
function scrollToMiddle(page) {
  page.win.scrollTo(40, 350);
  page.list.scrollTop = 150;
  page.list.scrollLeft = 120;
}

function place(page, ticket = TARGET) {
  return { pageX: page.win.scrollX, pageY: page.win.scrollY, listTop: page.list.scrollTop, listLeft: page.list.scrollLeft, row: viewportTop(page, ticket) };
}

async function open(page, ticket = TARGET) {
  buttonOf(page, ticket).fire('click');
  await page.settle();
}

function setFilter(page, id, value) {
  page.get(id).value = value;
  page.get(id).fire('change');
}

test('ALN-ADMINNAV: the list keeps every column, anchors each row on its Report ID and shows status and feedback as badges', async () => {
  const { env, tickets } = seeded();
  await adminRequest(env, `/admin/api/incidents/${tickets[2]}/status`, { method: 'POST', headers: { Authorization: `Bearer ${TOKEN}` },
    body: JSON.stringify({ status: 'awaiting_player_test', fixed_version: '', player_message: 'Try 0.2.1' }) });
  const page = await bugsPage(env);
  const head = page.get('bug-list').find((n) => n.tag === 'th').map((n) => n.textContent);
  assert.deepEqual(head, ['Report ID', 'Status', 'Player feedback', 'Submitted', 'Launcher', 'Game build', 'Operating system', 'Description']);
  assert.equal(shownTickets(page).length, 20);
  assert.equal(shownTickets(page)[7], TARGET);
  for (const row of rows(page)) assert.equal(row.id, `report-${row.children[0].textContent}`);
  assert.equal(new Set(rows(page).map((r) => r.id)).size, 20);
  assert.deepEqual(rows(page)[0].children.map((c) => c.className.split(' ').at(-1)), ['col-id', 'col-status', 'col-feedback', 'col-submitted',
    'col-launcher', 'col-build', 'col-os', 'bug-summary']);

  const status = rowOf(page, TARGET).children[1].children[0];
  assert.equal(status.className, 'badge status-badge new');
  assert.equal(status.textContent, 'New');
  const waiting = rowOf(page, tickets[2]).children;
  assert.equal(waiting[1].children[0].className, 'badge status-badge awaiting_player_test');
  assert.equal(waiting[1].textContent, 'Awaiting player test');
  assert.equal(waiting[2].children[0].className, 'badge feedback-badge pending');
  assert.equal(waiting[2].textContent, 'Awaiting response');
  assert.equal(rowOf(page, TARGET).children[2].textContent, '–');
});

test('ALN-ADMINNAV: badges stay on one line, status and feedback differ in shape, and every tone has a light and two dark values', () => {
  const rule = (selector) => ADMIN_CSS.split('\n').find((line) => line.startsWith(`${selector} {`)) ?? '';
  assert.match(rule('.badge'), /white-space: nowrap/);
  assert.match(rule('.badge'), /line-height: 18px/);
  assert.match(rule('.status-badge'), /border-radius: 4px/);
  assert.match(rule('.feedback-badge'), /border-radius: 999px/);
  assert.doesNotMatch(ADMIN_CSS, /td\.col-feedback \{[^}]*white-space: normal/);
  for (const status of ['new', 'investigating', 'awaiting_player_test', 'fixed', 'cannot_reproduce', 'duplicate', 'not_a_bug', 'closed']) {
    assert.ok(ADMIN_CSS.includes(`.status-badge.${status}`), status);
  }
  for (const feedback of ['pending', 'fixed', 'not_fixed']) assert.ok(ADMIN_CSS.includes(`.feedback-badge.${feedback}::before`), feedback);
  for (const token of ['--tone-warn', '--tone-wait', '--row-hover']) assert.equal(ADMIN_CSS.split(`${token}:`).length - 1, 3, token);
  assert.match(ADMIN_CSS, /#bug-list thead th \{ position: sticky; top: 0;/);
  assert.match(ADMIN_CSS, /#bug-list td\.bug-summary \{[^}]*min-width: 16em/);
  assert.match(ADMIN_CSS, /main\.wide \{ max-width: 1480px; \}/);
});

test('ALN-ADMINNAV: each filter label sits with its own field in one group, and the count sits with Refresh', () => {
  const filters = ADMIN_HTML.slice(ADMIN_HTML.indexOf('class="bug-filters"'), ADMIN_HTML.indexOf('id="bug-list-scroll"'));
  for (const [id, label] of [['bug-version', 'Launcher version'], ['bug-build', 'Game build'], ['bug-day', 'Date'],
    ['bug-status-filter', 'Status'], ['bug-feedback-filter', 'Player feedback']]) {
    assert.match(filters, new RegExp(`<div class="field"><label for="${id}">${label}</label>\\s*<(select|input) id="${id}"`), id);
  }
  assert.match(filters, /<div class="bug-filter-actions">\s*<button id="bug-refresh"[^>]*>Refresh<\/button>\s*<span id="bug-count"/);
  assert.match(ADMIN_HTML, /class="bug-filters" role="group" aria-label="Report filters"/);
});

test('ALN-ADMINNAV: filters work alone and together', async () => {
  const { env, tickets } = seeded();
  await adminRequest(env, `/admin/api/incidents/${tickets[3]}/status`, { method: 'POST', headers: { Authorization: `Bearer ${TOKEN}` },
    body: JSON.stringify({ status: 'investigating', fixed_version: '', player_message: '' }) });
  const page = await bugsPage(env);
  setFilter(page, 'bug-version', '0.2.0');
  assert.equal(shownTickets(page).length, 10);
  setFilter(page, 'bug-status-filter', 'investigating');
  assert.deepEqual(shownTickets(page), [tickets[3]]);
  assert.equal(page.get('bug-count').textContent, '1 of 20 reports');
  setFilter(page, 'bug-version', '0.1.1');
  assert.deepEqual(shownTickets(page), []);
  setFilter(page, 'bug-version', '');
  setFilter(page, 'bug-status-filter', '');
  setFilter(page, 'bug-feedback-filter', 'pending');
  assert.deepEqual(shownTickets(page), []);
  setFilter(page, 'bug-feedback-filter', '');
  assert.equal(shownTickets(page).length, 20);
});

test('ALN-ADMINNAV: opening a report remembers where it was, shows the detail and focuses its title', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  assert.equal(viewportTop(page, TARGET), LAYOUT.listTop - 350 + 90);
  await open(page);
  assert.equal(page.get('bug-detail').hidden, false);
  assert.equal(page.get('bug-title').textContent, TARGET);
  assert.equal(page.win.scrollY, DETAIL_TOP);
  assert.equal(page.active, page.get('bug-title'));
  assert.equal(page.get('bug-back').href, `#report-${TARGET}`);
  assert.equal(page.get('bug-back-end').href, `#report-${TARGET}`);
  assert.equal(page.list.scrollTop, 150, 'marking the selected row rebuilt the table without moving the list');
  assert.equal(page.list.scrollLeft, 120);
});

test('ALN-ADMINNAV: Back to report list returns to the same row, list offsets and page offsets, with no request', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  const before = place(page);
  await open(page);
  const asked = page.requests.length;
  const clicked = page.get('bug-back').fire('click');
  assert.equal(clicked.defaultPrevented, true, 'the link never changes the URL');
  assert.equal(page.get('bug-detail').hidden, true);
  assert.deepEqual(place(page), before);
  assert.equal(page.active, buttonOf(page, TARGET));
  assert.equal(page.requests.length, asked);
  assert.equal(page.get('bug-list-note').textContent, '');
  assert.equal(rows(page).filter((r) => r.className === 'selected').length, 0);
});

test('ALN-ADMINNAV: the link at the end of the report and Close report return the same way', async () => {
  for (const id of ['bug-back-end', 'bug-close']) {
    const { env } = seeded();
    const page = await bugsPage(env);
    scrollToMiddle(page);
    const before = place(page);
    await open(page);
    page.get(id).fire('click');
    assert.deepEqual(place(page), before, id);
    assert.equal(page.active, buttonOf(page, TARGET), id);
  }
});

test('ALN-ADMINNAV: filters are kept when a report is opened and closed', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  setFilter(page, 'bug-version', '0.2.0');
  setFilter(page, 'bug-build', 'CUSA00062 1.06 Europe');
  setFilter(page, 'bug-status-filter', 'new');
  const shown = shownTickets(page);
  page.list.scrollTop = 60;
  const before = place(page);
  await open(page);
  page.get('bug-back').fire('click');
  assert.equal(page.get('bug-version').value, '0.2.0');
  assert.equal(page.get('bug-build').value, 'CUSA00062 1.06 Europe');
  assert.equal(page.get('bug-status-filter').value, 'new');
  assert.equal(page.get('bug-feedback-filter').value, '');
  assert.deepEqual(shownTickets(page), shown);
  assert.deepEqual(place(page), before);
  assert.equal(page.requests.filter((r) => r.path === '/admin/api/incidents').length, 1);
});

test('ALN-ADMINNAV: after Save status the report stays open, says Saved, and Back returns to its row with the new status', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  const before = place(page);
  await open(page);
  page.get('bug-status').value = 'investigating';
  page.get('bug-status').fire('change');
  page.get('bug-message').value = 'Looking at it';
  page.get('bug-status-save').fire('click');
  page.get('bug-status-save').fire('click');
  await page.settle();
  const saves = page.requests.filter((r) => r.method === 'POST');
  assert.equal(saves.length, 1, 'a second click while saving sends nothing');
  assert.equal(saves[0].path, `/admin/api/incidents/${TARGET}/status`);
  assert.deepEqual(JSON.parse(saves[0].body), { status: 'investigating', fixed_version: '', player_message: 'Looking at it' });
  assert.equal(page.get('bug-status-note').textContent, 'Saved.');
  assert.equal(page.get('bug-status-save').disabled, false);
  assert.equal(page.get('bug-detail').hidden, false);
  assert.equal(page.list.scrollTop, 150);
  page.get('bug-back').fire('click');
  assert.deepEqual(place(page), before);
  assert.equal(rowOf(page, TARGET).children[1].textContent, 'Investigating');
  assert.equal(env.lobby.incidentForAdmin(TARGET).player_message, 'Looking at it');
});

test('ALN-ADMINNAV: a report hidden by the filter after its status changed returns to the saved offsets, not to another row', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  setFilter(page, 'bug-status-filter', 'new');
  scrollToMiddle(page);
  await open(page);
  page.get('bug-status').value = 'fixed';
  page.get('bug-fixed').value = '0.2.1';
  page.get('bug-status-save').fire('click');
  await page.settle();
  assert.ok(!shownTickets(page).includes(TARGET));
  page.get('bug-back').fire('click');
  assert.deepEqual([page.win.scrollX, page.win.scrollY, page.list.scrollTop, page.list.scrollLeft], [40, 350, 150, 120]);
  assert.equal(page.get('bug-list-note').textContent, `${TARGET} no longer matches the current filters.`);
  assert.equal(page.active, page.list);
  assert.equal(page.get('bug-status-filter').value, 'new');
  setFilter(page, 'bug-status-filter', '');
  assert.equal(page.get('bug-list-note').textContent, '', 'the note goes with the next change of the list');
});

test('ALN-ADMINNAV: a deleted report returns to the saved place with the deletion in the count', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  await open(page);
  page.get('bug-delete').fire('click');
  page.get('delete-confirm').fire('click');
  await page.settle();
  assert.equal(page.get('bug-detail').hidden, true);
  assert.ok(!shownTickets(page).includes(TARGET));
  assert.deepEqual([page.win.scrollX, page.win.scrollY, page.list.scrollTop, page.list.scrollLeft], [40, 350, 150, 120]);
  assert.equal(page.get('bug-count').textContent, `${TARGET} deleted. 19 reports`);
  assert.equal(page.get('bug-list-note').textContent, '');
});

test('ALN-ADMINNAV: a report removed elsewhere and gone after Refresh is named, and no other row is focused', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  await open(page);
  env.lobby.deleteIncident(TARGET);
  page.get('bug-refresh').fire('click');
  await page.settle();
  page.get('bug-back').fire('click');
  assert.equal(page.get('bug-list-note').textContent, `${TARGET} is no longer in the report list.`);
  assert.equal(page.active, page.list);
  assert.deepEqual([page.win.scrollY, page.list.scrollTop], [350, 150]);
});

test('ALN-ADMINNAV: after Refresh brings newer reports the anchor finds the row where it moved, at the same height on screen', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  const before = place(page);
  await open(page);
  addNewer(env, 3);
  page.get('bug-refresh').fire('click');
  await page.settle();
  assert.equal(shownTickets(page).indexOf(TARGET), 10);
  page.get('bug-back').fire('click');
  assert.equal(viewportTop(page, TARGET), before.row);
  assert.equal(page.list.scrollTop, 150 + 3 * LAYOUT.row);
  assert.deepEqual([page.win.scrollX, page.win.scrollY, page.list.scrollLeft], [40, 350, 120]);
});

test('ALN-ADMINNAV: a row that cannot sit at its old list height keeps its height on screen through the page', async () => {
  const { env } = seeded(12, 11);
  const page = await bugsPage(env);
  page.win.scrollTo(0, 300);
  page.list.scrollTop = 90;
  const before = place(page);
  await open(page);
  for (let row = 0; row < 5; row++) env.lobby.deleteIncident(ticketAt(row));
  page.get('bug-refresh').fire('click');
  await page.settle();
  page.get('bug-back').fire('click');
  assert.equal(page.list.scrollTop, 0, 'seven rows fit the list without scrolling');
  assert.equal(viewportTop(page, TARGET), before.row);
  assert.equal(page.win.scrollY, 300 - 2 * LAYOUT.row);
});

test('ALN-ADMINNAV: with a report open the list still filters, refreshes and switches reports from a new place', async () => {
  const { env, tickets } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  await open(page);
  page.win.scrollTo(0, 100);
  page.list.scrollTop = 0;
  page.list.scrollLeft = 0;
  const second = place(page, tickets[2]);
  await open(page, tickets[2]);
  assert.equal(page.get('bug-title').textContent, tickets[2]);
  assert.equal(page.get('bug-back').href, `#report-${tickets[2]}`);
  page.get('bug-back').fire('click');
  assert.deepEqual(place(page, tickets[2]), second);
  assert.equal(page.active, buttonOf(page, tickets[2]));

  page.win.scrollTo(0, 200);
  await open(page, tickets[2]);
  page.win.scrollTo(0, 0);
  buttonOf(page, tickets[2]).fire('click');
  await page.settle();
  assert.equal(page.get('bug-detail').hidden, true, 'clicking the open Report ID closes it where the user is');
  assert.equal(page.win.scrollY, 0);
});

test('ALN-ADMINNAV: the navigation uses a real link and buttons, reachable by keyboard, before the title and after the log', () => {
  const detail = ADMIN_HTML.slice(ADMIN_HTML.indexOf('id="bug-detail"'));
  assert.match(detail, /<a id="bug-back" class="back-link" href="#bug-list-scroll">Back to report list<\/a>/);
  assert.match(detail, /<a id="bug-back-end" class="back-link bug-back-end" href="#bug-list-scroll">Back to report list<\/a>/);
  assert.ok(detail.indexOf('id="bug-back"') < detail.indexOf('id="bug-title"'));
  assert.ok(detail.indexOf('id="bug-log"') < detail.indexOf('id="bug-back-end"'));
  assert.ok(detail.indexOf('id="bug-back-end"') < detail.indexOf('id="bug-delete"'));
  assert.match(detail, /<h2 id="bug-title" tabindex="-1"><\/h2>/);
  assert.match(ADMIN_HTML, /id="bug-list-scroll" class="scroll bug-list" tabindex="0" role="region" aria-label="Bug reports"/);
  assert.match(ADMIN_JS, /var button = el\('button', 'ticket', r\.ticket\);\s+button\.type = 'button';/);
  assert.match(ADMIN_CSS, /button\.ticket:focus-visible, \.back-link:focus-visible \{ outline/);
});

test('ALN-ADMINNAV: nothing about the place, the report or the token reaches the URL, history or storage', async () => {
  assert.ok(!/location\.|history\.(push|replace)State|localStorage|document\.cookie/.test(ADMIN_JS));
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  await open(page);
  page.get('bug-message').value = 'private note to the player';
  page.get('bug-status-save').fire('click');
  await page.settle();
  page.get('bug-back').fire('click');
  assert.deepEqual([...page.store.keys()].sort(), ['aln-dashboard-token', 'aln-dashboard-view']);
  assert.equal(page.store.get('aln-dashboard-view'), 'bugs');
  assert.equal(page.get('bug-back').href, `#report-${TARGET}`);
  assert.ok(page.requests.every((r) => !r.path.includes(TOKEN) && !r.path.includes('private')));
});

test('ALN-ADMINNAV: Sign out forgets the open report and its place; signing in again starts clean', async () => {
  const { env } = seeded();
  const page = await bugsPage(env);
  scrollToMiddle(page);
  await open(page);
  page.get('signout').fire('click');
  assert.equal(page.get('dash').hidden, true);
  assert.equal(page.get('login').hidden, false);
  assert.equal(page.get('bug-detail').hidden, true);
  assert.equal(page.store.size, 0);
  assert.equal(page.get('main').className, '');

  page.get('token').value = TOKEN;
  page.get('login').fire('submit');
  await page.settle();
  page.get('tab-bugs').fire('click');
  await page.settle();
  assert.equal(page.get('main').className, 'wide');
  const asked = page.requests.length;
  page.get('bug-close').fire('click');
  assert.equal(page.requests.length, asked);
  assert.equal(page.get('bug-list-note').textContent, '', 'no stale place survives the sign-out');
  assert.equal(shownTickets(page).length, 20);
});

test('ALN-ADMINNAV: the admin API set is unchanged and the Dashboard tab is untouched', async () => {
  assert.deepEqual([...ADMIN_JS.matchAll(/api\('([^']+)/g)].map((m) => m[1]).sort(),
    ['/admin/api/history?days=', '/admin/api/incidents', '/admin/api/incidents/', '/admin/api/summary']);
  assert.equal([...ADMIN_JS.matchAll(/fetch\(/g)].length, 1);
  assert.ok(!/innerHTML|outerHTML|insertAdjacentHTML|eval\(/.test(ADMIN_JS));
  const dashboard = ADMIN_HTML.slice(ADMIN_HTML.indexOf('id="view-dashboard"'), ADMIN_HTML.indexOf('id="view-bugs"'));
  assert.ok(!dashboard.includes('bug-') && !dashboard.includes('back-link'));

  const { env } = seeded();
  const page = await adminPage(env, { stored: { 'aln-dashboard-token': TOKEN } });
  assert.deepEqual(page.requests.map((r) => r.path).sort(), ['/admin/api/history?days=30', '/admin/api/summary']);
  assert.equal(page.get('c-online').textContent, '0');
  page.get('tab-bugs').fire('click');
  await page.settle();
  assert.equal(page.get('main').className, 'wide');
  assert.equal(page.get('top').className, 'top wide');
  page.get('tab-dashboard').fire('click');
  await page.settle();
  assert.equal(page.get('main').className, '');
  assert.equal(page.get('top').className, 'top');
  assert.equal(page.get('view-dashboard').hidden, false);
  assert.equal(page.requests.filter((r) => r.path === '/admin/api/summary').length, 2);
});
