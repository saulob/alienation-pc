import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys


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
    return {'files': {name: entries[name] for name in sorted(entries)},
            'warnings': sorted(set(w for w in (warning1, warning2) if w))}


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
    return result


def describe_changes(label, before, after):
    changes = differences(before, after)
    return ([f'working tree changed during {label}:'] + changes) if changes else []


def main():
    if sys.argv[1] == 'snapshot':
        data = snapshot(Path(sys.argv[2]))
        Path(sys.argv[3]).write_text(json.dumps(data, ensure_ascii=True, indent=2) + '\n', encoding='utf-8')
        for warning in data['warnings']:
            print(f'git warning: {warning}')
    elif sys.argv[1] == 'compare':
        before = json.loads(Path(sys.argv[2]).read_text(encoding='utf-8'))
        after = json.loads(Path(sys.argv[3]).read_text(encoding='utf-8'))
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
