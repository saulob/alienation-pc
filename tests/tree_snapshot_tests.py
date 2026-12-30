import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import stat
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'tests' / 'support'))
from test_temp_dir import isolated_temp_directory, remove_owned_directory

spec = importlib.util.spec_from_file_location('tree_snapshot', ROOT / 'tools' / 'tree_snapshot.py')
tree = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tree)

checks = 0


def check(condition, name):
    global checks
    checks += 1
    if not condition:
        raise AssertionError(name)


def init_bare(directory, env):
    # Ubuntu 20.04's Git 2.25 has no `init -b`, so the test branch is set after initialization.
    subprocess.run(['git', 'init', '--bare', str(directory)], env=env, check=True, capture_output=True)
    subprocess.run(['git', '--git-dir', str(directory), 'symbolic-ref', 'HEAD', 'refs/heads/test'],
                   env=env, check=True, capture_output=True)


with isolated_temp_directory(ROOT, 'tree-cleanup-tests') as fixture:
    nested = fixture / 'nested'
    nested.mkdir()
    readonly = nested / 'readonly'
    readonly.write_bytes(b'object')
    readonly.chmod(stat.S_IREAD)
    remove_owned_directory(nested, fixture, ROOT)
    check(not nested.exists(), 'read-only nested cleanup')
    denied = fixture / 'denied'
    denied.mkdir()
    item = denied / 'writable'
    item.write_bytes(b'denied')
    def denied_removal(path, onerror):
        error = PermissionError('simulated permission denial')
        onerror(os.unlink, str(item), (PermissionError, error, None))
    with mock.patch('test_temp_dir.shutil.rmtree', side_effect=denied_removal):
        try:
            remove_owned_directory(denied, fixture, ROOT)
            raise AssertionError('permission denial ignored')
        except PermissionError:
            check(bool(item.stat().st_mode & stat.S_IWRITE), 'permission denial preserved')
    metadata = fixture / 'metadata'
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('GIT_')}
    env.update(HOME=str(fixture), XDG_CONFIG_HOME=str(fixture), GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull)
    init_bare(metadata, env)
    subprocess.run(['git', '--git-dir', str(metadata), 'hash-object', '-w', '--stdin'], input=b'object',
                   env=env, check=True, capture_output=True)
    objects = [p for p in (metadata / 'objects').rglob('*') if p.is_file()]
    check(bool(objects), 'git object created')
    for obj in objects:
        obj.chmod(stat.S_IREAD)
    remove_owned_directory(metadata, fixture, ROOT)
    check(not metadata.exists(), 'read-only git object cleanup')
check(not fixture.exists(), 'cleanup fixture removed')

if '--cleanup-only' in sys.argv:
    print(f'cleanup tests passed: {checks} checks')
    sys.exit(0)

with isolated_temp_directory(ROOT, 'tree-snapshot-tests') as fixture:
    work = fixture / 'work'
    metadata = fixture / 'metadata'
    work.mkdir()
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('GIT_')}
    ignore = fixture / 'ignore'
    ignore.write_text('', encoding='utf-8')
    env.update(HOME=str(fixture), XDG_CONFIG_HOME=str(fixture), GIT_CONFIG_NOSYSTEM='1',
               GIT_CONFIG_GLOBAL=os.devnull, GIT_OPTIONAL_LOCKS='0', GIT_CONFIG_COUNT='1',
               GIT_CONFIG_KEY_0='core.excludesfile', GIT_CONFIG_VALUE_0=str(ignore))
    init_bare(metadata, env)
    env.update(GIT_DIR=str(metadata), GIT_WORK_TREE=str(work))
    with mock.patch.dict(os.environ, env, clear=True):
        def command(*args):
            subprocess.run(['git', '-C', str(work), *args], env=env, check=True, capture_output=True)

        tracked = work / 'tracked.txt'
        tracked.write_bytes(b'one\n')
        command('add', 'tracked.txt')
        original = tree.snapshot(work)
        check(tree.differences(original, tree.snapshot(work)) == [], 'unchanged')
        tracked.write_bytes(b'two\n')
        check(tree.differences(original, tree.snapshot(work)) == ['worktree changed: tracked.txt'], 'modified')
        check(tree.describe_changes('suite A', original, tree.snapshot(work)) ==
              ['working tree changed during suite A:', 'worktree changed: tracked.txt'], 'suite attribution')
        tracked.write_bytes(b'one\r\n')
        check(tree.differences(original, tree.snapshot(work)) == ['worktree changed: tracked.txt'], 'line ending')
        tracked.write_bytes(b'one\n')
        added = work / 'added.txt'
        added.write_bytes(b'new')
        check(tree.differences(original, tree.snapshot(work)) == ['added: added.txt'], 'untracked addition')
        with_added = tree.snapshot(work)
        added.unlink()
        check(tree.differences(with_added, tree.snapshot(work)) == ['removed: added.txt'], 'untracked removal')
        tracked.unlink()
        check(tree.differences(original, tree.snapshot(work)) == ['worktree changed: tracked.txt'], 'tracked removal')
        tracked.write_bytes(b'staged\n')
        command('add', 'tracked.txt')
        check('index changed: tracked.txt' in tree.differences(original, tree.snapshot(work)), 'staged change')
        (work / 'z.txt').write_bytes(b'z')
        (work / 'a.txt').write_bytes(b'a')
        check(list(tree.snapshot(work)['files']) == ['a.txt', 'tracked.txt', 'z.txt'], 'ordering')
        def run_tool(*arguments):
            return subprocess.run([sys.executable, '-I', '-B', str(ROOT / 'tools' / 'tree_snapshot.py'), *map(str, arguments)],
                                  env=env, check=False, capture_output=True, text=True)
        first, second, third = (fixture / f'{name}.json' for name in ('first', 'second', 'third'))
        check(run_tool('snapshot', work, first).returncode == 0, 'snapshot alone')
        same = run_tool('snapshot', work, second, first, 'suite B')
        check(same.returncode == 0 and not same.stdout.strip() and second.is_file(), 'snapshot with nothing changed')
        (work / 'left.txt').write_text('x', encoding='utf-8')
        changed = run_tool('snapshot', work, third, second, 'suite B')
        check(changed.returncode == 1 and changed.stdout.splitlines() ==
              ['working tree changed during suite B:', 'added: left.txt'], 'snapshot with a change')
        apart = run_tool('compare', second, third, 'suite B')
        check((apart.returncode, apart.stdout) == (changed.returncode, changed.stdout), 'and as two calls say it')
        check(run_tool('snapshot', work, third, fixture / 'missing.json', 'suite B').returncode == 2, 'a lost earlier snapshot is an error')
        (work / 'left.txt').unlink()
        empty = work / 'empty-residue'
        empty.mkdir()
        with_empty = tree.snapshot(work)
        check(tree.differences(with_empty, with_empty) == [], 'empty directory stable')
        checked = subprocess.run([sys.executable, '-I', '-B', str(ROOT / 'tools' / 'tree_snapshot.py'), 'check', str(work)],
                                 env=env, check=False, capture_output=True, text=True)
        check(checked.returncode == 3 and 'empty directory: empty-residue' in checked.stdout,
              'check does not report the empty directory')
        empty.rmdir()
        without_empty = tree.snapshot(work)
        check('removed empty directory: empty-residue' in tree.differences(with_empty, without_empty),
              'empty directory removal')
        empty.mkdir()
        check('added empty directory: empty-residue' in tree.differences(without_empty, tree.snapshot(work)),
              'empty directory addition')
        empty.rmdir()
        cache = work / '__pycache__'
        cache.mkdir()
        (cache / 'stray.cpython-314.pyc').write_bytes(b'bytecode')
        with_cache = tree.snapshot(work)
        check('added bytecode: __pycache__' in tree.differences(without_empty, with_cache), 'bytecode directory')
        check('added bytecode: __pycache__/stray.cpython-314.pyc' in tree.differences(without_empty, with_cache),
              'bytecode file')
        checked = subprocess.run([sys.executable, '-I', '-B', str(ROOT / 'tools' / 'tree_snapshot.py'), 'check', str(work)],
                                 env=env, check=False, capture_output=True, text=True)
        check(checked.returncode == 3 and 'bytecode: __pycache__' in checked.stdout,
              'check does not report bytecode')
        (cache / 'stray.cpython-314.pyc').unlink()
        cache.rmdir()
        check('removed bytecode: __pycache__' in tree.differences(with_cache, tree.snapshot(work)),
              'bytecode removal')
        with mock.patch.object(Path, 'read_bytes', side_effect=PermissionError('unreadable')):
            try:
                tree.snapshot(work)
                raise AssertionError('unreadable file accepted')
            except PermissionError:
                checks += 1
        with mock.patch.object(tree.subprocess, 'run', return_value=subprocess.CompletedProcess([], 1, b'', b'bad command')):
            try:
                tree.git(work, 'bad')
                raise AssertionError('git failure accepted')
            except RuntimeError:
                checks += 1
        with mock.patch.object(tree.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, b'output', b'warning')):
            check(tree.git(work, 'test') == (b'output', 'warning'), 'stderr separated')
        with mock.patch.object(tree.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, b'', b"warning: unable to access custom exclusions")):
            try:
                tree.git(work, 'test')
                raise AssertionError('ignore access failure accepted')
            except RuntimeError:
                checks += 1
        with mock.patch.object(tree.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0, b'', b"warning: could not open directory: permission denied")):
            try:
                tree.git(work, 'test')
                raise AssertionError('unreadable directory accepted')
            except RuntimeError:
                checks += 1

check(not fixture.exists(), 'git fixture removed')
print(f'tree snapshot tests passed: {checks} checks')
