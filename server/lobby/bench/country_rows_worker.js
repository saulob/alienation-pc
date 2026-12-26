// The Durable Object of country_report.mjs --rows, on a local workerd only.
import { DurableObject } from 'cloudflare:workers';

import { fill, play } from './country_data.js';
import { Lobby } from './now/lobby.js';
import { Rankings } from './now/rankings.js';
import { Rankings as Released } from './released/rankings.js';

export class Bench extends DurableObject {
  fetch(request) {
    const missions = Number(new URL(request.url).searchParams.get('missions'));
    const { storage } = this.ctx;
    const count = { read: 0, written: 0 };
    const exec = (query, ...args) => {
      const cursor = storage.sql.exec(query, ...args);
      const found = cursor.toArray();
      count.read += cursor.rowsRead;
      count.written += cursor.rowsWritten;
      return found;
    };
    const sql = { all: exec, get: (...args) => exec(...args)[0], run: exec, transaction: (work) => storage.transactionSync(work) };
    let time = 1_700_000_000_000;
    const now = () => time;
    new Lobby({ sql, sockets: () => [], now, setAlarm: () => {}, log: () => {} });
    fill(sql, missions);
    const cost = (rankings) => {
      Object.assign(count, { read: 0, written: 0 });
      rankings.countryReport();
      return { ...count };
    };
    const old = new Released(sql, now);
    cost(old);
    time += 1000;
    const before = cost(old);
    const first = cost(new Rankings(sql, now));
    const rankings = new Rankings(sql, now);
    const restart = cost(rankings);
    const idle = cost(rankings);
    play(sql, missions, 1);
    const mission = cost(rankings);
    return Response.json({ before, first, restart, idle, mission, now: JSON.stringify(rankings.countryReport().current_stats), released: JSON.stringify(old.countryReport().current_stats) });
  }
}

export default {
  fetch(request, env) {
    const { search } = new URL(request.url);
    return search ? env.BENCH.get(env.BENCH.idFromName(search)).fetch(request) : new Response('ready');
  },
};
