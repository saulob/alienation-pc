// Properties of the Worker with counter-proofs: copies of it with one mistake that the same property has to notice.
import assert from 'node:assert/strict';
import { cpSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { after, test } from 'node:test';
import { fileURLToPath, pathToFileURL } from 'node:url';

import { makeTestDirectory } from '../../../../tests/support/test_temp_dir.mjs';
import * as current from '../harness.js';

const lobbyFolder = fileURLToPath(new URL('../../', import.meta.url));
export const REACHED = 'globalThis.alnMutationReached()';

let checks = 0;
let reached = 0;
globalThis.alnMutationReached = () => { reached += 1; return true; };

// What a property saw when it does not hold.
class Seen extends Error {}
export const show = (value) => JSON.stringify(value) ?? 'undefined';
export function expect(condition, seen) {
  checks += 1;
  if (!condition) throw new Seen(seen);
}
export const same = (got, wanted, what) => expect(show(got) === show(wanted), `${what}: ${show(got)}, not ${show(wanted)}`);

export function openFixture(prefix) {
  const fixture = makeTestDirectory(fileURLToPath(new URL('../../../../', import.meta.url)), prefix);
  after(() => fixture.remove());
  process.on('exit', (code) => console.log(`${checks} checks, ${code ? 1 : 0} failures`));
  return fixture;
}

// A copy of the Worker with `edits`; answers with its test harness.
export function writeMutant(fixture, { id, edits, file: changed = 'rankings.js' }) {
  let text = readFileSync(join(lobbyFolder, 'src', changed), 'utf8').replaceAll('\r', '');
  for (const [old, now] of edits) {
    if (text.split(old).length !== 2) throw new Error(`the text to change occurs ${text.split(old).length - 1} times: ${old}`);
    text = text.split(old).join(now);
  }
  const folder = join(fixture.path, id);
  for (const part of ['src', 'local', 'test']) mkdirSync(join(folder, part), { recursive: true });
  cpSync(join(lobbyFolder, 'src'), join(folder, 'src'), { recursive: true });
  for (const file of ['package.json', 'local/host.js', 'test/harness.js']) cpSync(join(lobbyFolder, file), join(folder, file));
  writeFileSync(join(folder, 'src', changed), text);
  return pathToFileURL(join(folder, 'test', 'harness.js')).href;
}

const baselines = new Map();

// properties: {key: [title, (harness) => void]}, each run on the Worker of this tree.
export function proveProperties(properties) {
  for (const [key, [title, property]] of Object.entries(properties)) {
    test(title, () => {
      try {
        property(current);
        baselines.set(key, '');
      } catch (error) {
        baselines.set(key, error.message);
        throw error;
      }
    });
  }
}

export function proveMutants(fixture, properties, mutants) {
  for (const mutant of mutants) {
    test(`counter-proof: ${mutant.id}`, async () => {
      const [title, property] = properties[mutant.property];
      const baseline = baselines.get(mutant.property);
      let outcome = 'INFRASTRUCTURE ERROR';
      let seen = '';
      if (baseline !== '') {
        outcome = 'BASELINE FAILED';
        seen = `not run, the unchanged source has: ${baseline}`;
      } else {
        try {
          const worker = await import(writeMutant(fixture, mutant));
          reached = 0;
          const before = checks;
          try { property(worker); } catch (error) {
            if (!(error instanceof Seen)) throw error;
            seen = error.message;
          }
          checks = before;
          if (!reached) outcome = 'NOT EXERCISED';
          else if (!seen) outcome = 'SURVIVED';
          else if (seen.includes(mutant.symptom)) outcome = 'DETECTED';
        } catch (error) {
          seen = `the check broke: ${error.message}`;
        }
      }
      checks += 1;
      const record = `${outcome} ${mutant.id} | property: ${title} | expected: ${mutant.symptom} | observed: ${(seen || 'the property holds').replace(/\s+/g, ' ')}`;
      // Under `node --test` the runner would put its own marks in front of the record, which test.ps1 calls torn.
      if (!process.env.NODE_TEST_CONTEXT) console.log(`MUTATION ${record}`);
      assert.equal(outcome, 'DETECTED', record);
    });
  }
}
