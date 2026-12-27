// The Worker of version 0.3.0 as it was released, or of another commit, read from this repository's own history into `folder`.
import { execFileSync } from 'node:child_process';
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

export const RELEASED = '0515b5b7d787abe762b46eea9194f13c62d1929d'; // v0.3.0
const checkout = fileURLToPath(new URL('../../../../', import.meta.url));

function git(args, options = {}) {
  try {
    return execFileSync('git', ['-c', 'safe.directory=*', ...args], { cwd: checkout, maxBuffer: 16 * 1024 * 1024, timeout: 60_000, stdio: ['pipe', 'pipe', 'pipe'], ...options });
  } catch (error) {
    throw new Error(`an earlier Worker cannot be read from the history of this repository (git ${args[0]}): ${`${error.stderr ?? ''}`.trim() || error.message}`);
  }
}

export async function releasedWorker(folder, commit = RELEASED) {
  const names = `${git(['ls-tree', '-r', '--name-only', commit, 'server/lobby/src'])}`.trim().split('\n');
  const found = git(['cat-file', '--batch'], { input: names.map((name) => `${commit}:${name}\n`).join('') });
  let at = 0;
  for (const name of names) {
    const end = found.indexOf(10, at);
    const [, kind, size] = `${found.subarray(at, end)}`.split(' ');
    if (kind !== 'blob') throw new Error(`${name} is not in ${commit}`);
    const file = join(folder, name.slice('server/lobby/'.length));
    mkdirSync(dirname(file), { recursive: true });
    writeFileSync(file, found.subarray(end + 1, end + 1 + Number(size)));
    at = end + 2 + Number(size);
  }
  writeFileSync(join(folder, 'package.json'), '{ "type": "module" }\n');
  return import(pathToFileURL(join(folder, 'src/lobby.js')).href);
}
