import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys

# Generated output and repository configuration are not source changes. Build and game folders are ignored by Git but
# can be large; the checks below still cover every directory that can hold source, tests or tooling.
SKIP_ROOTS = {'.git', '.claude', '.venv', 'build', 'cache', 'dist', 'game', 'user', 'out', 'node_modules'}
SKIP_ANYWHERE = {'.git', '.claude', '.venv', 'node_modules', '.wrangler'}


def stray_entries(root):
    empty_directories = []
    bytecode = []
    for base, directories, files in os.walk(root):
        relative = os.path.relpath(base, root)
        kept = []
        for name in directories:
            if name in SKIP_ANYWHERE or (relative == '.' and name in SKIP_ROOTS):
                continue
            path = os.path.join('' if relative == '.' else relative, name)
            if name == '__pycache__':
                bytecode.append(path.replace(os.sep, '/'))
                for child in os.scandir(os.path.join(base, name)):
                    if child.is_file() and child.name.endswith(('.pyc', '.pyo')):
                        bytecode.append(os.path.join(path, child.name).replace(os.sep, '/'))
                continue
            kept.append(name)
        directories[:] = kept
        for name in files:
            if name.endswith(('.pyc', '.pyo')):
                path = os.path.join('' if relative == '.' else relative, name)
                bytecode.append(path.replace(os.sep, '/'))
        if relative != '.' and not directories and not files:
            empty_directories.append(relative.replace(os.sep, '/'))
    return sorted(set(empty_directories)), sorted(set(bytecode))


def git(root, *args):
    env = os.environ.copy()
    env['GIT_OPTIONAL_LOCKS'] = '0'
    result = subprocess.run(['git', '-C', str(root), *args], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, env=env, check=False)
    warning = result.stderr.decode('utf-8', 'replace').strip()
    if result.returncode or any(text in warning.lower() for text in
                                ('unable to access', 'could not open directory', 'permission denied')):
        raise RuntimeError(f"git {' '.join(args)} failed ({result.returncode}): {warning}")
    return result.stdout, warning


def snapshot(root):
    index, warning1 = git(root, 'ls-files', '--stage', '-z')
    others, warning2 = git(root, 'ls-files', '--others', '--exclude-standard', '-z')
    entries = {}
    for item in index.split(b'\0'):
        if item:
            metadata, name = item.split(b'\t', 1)
            path = os.fsdecode(name)
            entries.setdefault(path, {'index': []})['index'].append(metadata.decode('ascii'))
    for name in others.split(b'\0'):
        if name:
            entries.setdefault(os.fsdecode(name), {'index': []})
    for name in sorted(entries):
        entry = entries[name]
        path = root / name
        try:
            info = path.lstat()
        except FileNotFoundError:
            entry['worktree'] = 'missing'
            continue
        if stat.S_ISLNK(info.st_mode):
            data = os.fsencode(os.readlink(path))
            kind = 'symlink'
        elif stat.S_ISREG(info.st_mode):
            data = path.read_bytes()
            kind = 'file'
        else:
            raise RuntimeError(f'unsupported filesystem entry: {name}')
        entry['worktree'] = {'type': kind, 'sha256': hashlib.sha256(data).hexdigest(),
                             'mode': stat.S_IMODE(info.st_mode)}
        entry['index'].sort()
    empty_directories, bytecode = stray_entries(root)
    return {'files': {name: entries[name] for name in sorted(entries)},
            'empty_directories': empty_directories,
            'bytecode': bytecode,
            'warnings': sorted(set(w for w in (warning1, warning2) if w))}


def read_snapshot(path):
    return json.loads(Path(path).read_text(encoding='utf-8'))


def differences(before, after):
    result = []
    a, b = before['files'], after['files']
    for path in sorted(set(a) | set(b)):
        if path not in a:
            result.append(f'added: {path}')
        elif path not in b:
            result.append(f'removed: {path}')
        else:
            if a[path]['index'] != b[path]['index']:
                result.append(f'index changed: {path}')
            if a[path]['worktree'] != b[path]['worktree']:
                result.append(f'worktree changed: {path}')
    for label, key in (('empty directory', 'empty_directories'), ('bytecode', 'bytecode')):
        old, new = set(before.get(key, [])), set(after.get(key, []))
        for path in sorted(new - old):
            result.append(f'added {label}: {path}')
        for path in sorted(old - new):
            result.append(f'removed {label}: {path}')
    return result


def describe_changes(label, before, after):
    changes = differences(before, after)
    return ([f'working tree changed during {label}:'] + changes) if changes else []


def main():
    if sys.argv[1] == 'check':
        data = snapshot(Path(sys.argv[2]))
        stray = [f'empty directory: {path}' for path in data['empty_directories']]
        stray += [f'bytecode: {path}' for path in data['bytecode']]
        for warning in data['warnings']:
            print(f'git warning: {warning}')
        if stray:
            print('\n'.join(stray))
            return 3
    elif sys.argv[1] == 'snapshot':
        data = snapshot(Path(sys.argv[2]))
        Path(sys.argv[3]).write_text(json.dumps(data, ensure_ascii=True, indent=2) + '\n', encoding='utf-8')
        for warning in data['warnings']:
            print(f'git warning: {warning}')
        if len(sys.argv) > 4:
            changes = describe_changes(sys.argv[5], read_snapshot(sys.argv[4]), data)
            print('\n'.join(changes))
            return bool(changes)
    elif sys.argv[1] == 'compare':
        before, after = read_snapshot(sys.argv[2]), read_snapshot(sys.argv[3])
        changes = describe_changes(sys.argv[4], before, after) if len(sys.argv) > 4 else differences(before, after)
        print('\n'.join(changes))
        return bool(changes)
    else:
        raise ValueError('unknown operation')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as exc:
        print(f'tree snapshot failed: {exc}', file=sys.stderr)
        sys.exit(2)
