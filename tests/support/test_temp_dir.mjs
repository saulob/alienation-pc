import { lstatSync, mkdtempSync, readdirSync, realpathSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, isAbsolute, join, relative, sep } from 'node:path';

const forbidden = new Set(['.', '..', '.git', '.claude']);
const same = (a, b) => process.platform === 'win32' ? a.toLowerCase() === b.toLowerCase() : a === b;
const within = (path, root) => {
  const rest = relative(root, path);
  return !isAbsolute(rest) && rest !== '..' && !rest.startsWith('..' + sep);
};

function canonical(path) {
  if (!isAbsolute(path) || path.split(/[\\/]/).some(part => forbidden.has(part.toLowerCase()))) {
    throw new Error(`unsafe test path: ${path}`);
  }
  for (let entry = path; ; entry = dirname(entry)) {
    if (lstatSync(entry).isSymbolicLink()) throw new Error(`linked test path: ${entry}`);
    if (dirname(entry) === entry) break;
  }
  const real = realpathSync.native(path);
  if (real.split(/[\\/]/).some(part => forbidden.has(part.toLowerCase()))) {
    throw new Error(`unsafe canonical test path: ${real}`);
  }
  return real;
}

export function makeTestDirectory(checkout, prefix) {
  const parent = canonical(tmpdir());
  const repo = realpathSync.native(checkout);
  if (within(parent, repo) || !/^[a-z0-9-]+$/.test(prefix)) throw new Error(`unsafe temporary parent: ${parent}`);
  const path = mkdtempSync(join(parent, prefix + '-'));
  function removeFile(name) {
    if (!/^[a-z0-9][a-z0-9.-]*$/.test(name)) throw new Error(`unsafe test filename: ${name}`);
    const file = join(canonical(path), name);
    try {
      if (!lstatSync(canonical(file)).isFile()) throw new Error(`test file is not regular: ${file}`);
      rmSync(file);
    } catch (error) {
      if (error.code !== 'ENOENT') throw error;
    }
  }
  function remove() {
    function validate(entry) {
      if (!within(canonical(entry), path)) throw new Error(`test cleanup path escapes fixture: ${entry}`);
      if (lstatSync(entry).isDirectory()) {
        for (const child of readdirSync(entry)) validate(join(entry, child));
      }
    }
    if (!same(dirname(path), parent) || within(path, repo) || within(repo, path)) {
      throw new Error(`unsafe test cleanup path: ${path}`);
    }
    validate(path);
    rmSync(path, { recursive: true, maxRetries: 20, retryDelay: 500 });
  }
  return { path, remove, removeFile };
}
