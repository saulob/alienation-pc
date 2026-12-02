#!/usr/bin/env python3
"""The official packagers must build Release, refuse another configuration or pending work, and keep the development
default at RelWithDebInfo. On Linux the shell gate is exercised on small synthetic build directories."""
from __future__ import annotations

import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
isolated_temp_directory = runpy.run_path(str(ROOT / 'tests' / 'support' / 'test_temp_dir.py'))['isolated_temp_directory']
RELEASE_FLAGS = '-O2 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src'
checks = 0
failures = 0


def check(condition: bool, message: str) -> None:
    global checks, failures
    checks += 1
    if not condition:
        failures += 1
        print(f'FAIL: {message}')


def read(name: str) -> str:
    return (ROOT / name).read_text(encoding='utf-8')


def check_wiring() -> None:
    cmake = read('CMakeLists.txt')
    check('set(CMAKE_C_FLAGS_RELEASE "-O2 -g -DNDEBUG" CACHE STRING' in cmake and
          'set(CMAKE_CXX_FLAGS_RELEASE "-O2 -g -DNDEBUG" CACHE STRING' in cmake,
          'CMakeLists.txt does not set the explicit Release optimization policy')
    check('-fdebug-prefix-map=${CMAKE_SOURCE_DIR}=/aln/src' in cmake and
          '-fdebug-prefix-map=${CMAKE_BINARY_DIR}=/aln/build' in cmake, 'the Release debug paths are not fixed')
    check('-O3' not in cmake, 'CMakeLists.txt names -O3')
    windows = read('tools/package.ps1')
    linux = read('tools/package-linux.sh')
    release_linux = read('tools/package-release-linux.sh')
    check("$config = 'Release'" in windows, 'tools/package.ps1 does not select Release')
    check('Get-ReleaseBuildProblems' in windows and 'Get-BuildConfigDirectory $config' in windows,
          'tools/package.ps1 does not verify the Release build')
    check('--config Release' in linux and 'check-release-build.sh' in linux and 'build/cmake/linux-release' in linux,
          'tools/package-linux.sh does not build and verify Release')
    check('--clean' in release_linux and 'rm -rf build/cmake/linux' not in release_linux,
          'tools/package-release-linux.sh removes a build directory outside the packager')
    check("$Config = 'RelWithDebInfo'" in read('tools/build.ps1') and 'config=RelWithDebInfo' in read('tools/build.sh'),
          'the development build no longer defaults to RelWithDebInfo')
    check('stray_entries' in read('tools/tree_snapshot.py') and "sys.argv[1] == 'check'" in read('tools/tree_snapshot.py'),
          'the tree snapshot does not report stray directories and bytecode')
    check('tree_snapshot.py" check' in read('tools/build.sh'), 'tools/build.sh does not check for repository residue')
    check("Invoke-TreeSnapshot @('check', $root)" in read('tools/test.ps1'),
          'tools/test.ps1 does not check for repository residue')


def make_build(directory: Path, config: str, flags: str, run: bool, debug: bool = True) -> Path:
    (directory / 'bin').mkdir(parents=True)
    (directory / 'src.c').write_text('int main(void) { return 0; }\n', encoding='utf-8')
    (directory / 'CMakeCache.txt').write_text(
        f'CMAKE_BUILD_TYPE:STRING={config}\n'
        f'CMAKE_C_FLAGS_RELEASE:STRING={flags}\n'
        f'CMAKE_CXX_FLAGS_RELEASE:STRING={flags}\n', encoding='utf-8')
    (directory / 'build.ninja').write_text(
        'rule cc\n'
        f'  command = touch $out && echo {flags}\n'
        'rule link\n'
        f'  command = touch $out && echo {flags}\n'
        'build obj.o: cc src.c\n'
        'build bin/alienation: link obj.o\n'
        'build alienation: phony bin/alienation\n', encoding='utf-8')
    if run:
        subprocess.run(['ninja', '-C', str(directory), 'alienation'], check=True, capture_output=True)
        shutil.copy('/bin/true', directory / 'bin' / 'alienation')
        if debug:
            subprocess.run(['objcopy', '--add-section', '.debug_info=/dev/null', str(directory / 'bin' / 'alienation')],
                           check=True)
    return directory / 'bin' / 'alienation'


def check_shell_gate() -> None:
    if os.name == 'nt':
        return
    gate = ROOT / 'tools' / 'check-release-build.sh'
    with isolated_temp_directory(ROOT, 'aln-release-config') as fixture:
        release = make_build(fixture / 'release', 'Release', RELEASE_FLAGS, run=True)
        result = subprocess.run(['bash', str(gate), str(fixture / 'release'), str(release)],
                                capture_output=True, text=True)
        check(result.returncode == 0, f'the Release gate refused a Release build: {result.stderr.strip()}')
        check('Release build verified' in result.stdout, 'the Release gate does not say what it verified')

        dev = make_build(fixture / 'dev', 'RelWithDebInfo', '-O2 -g -DNDEBUG', run=False)
        result = subprocess.run(['bash', str(gate), str(fixture / 'dev'), str(dev)],
                                capture_output=True, text=True)
        check(result.returncode != 0, 'the Release gate accepted RelWithDebInfo')
        check('Release' in result.stderr or 'RelWithDebInfo' in result.stderr,
              'the Release gate did not name the wrong configuration')

        stale = make_build(fixture / 'stale', 'Release', RELEASE_FLAGS, run=True)
        os.utime(fixture / 'stale' / 'src.c', None)
        result = subprocess.run(['bash', str(gate), str(fixture / 'stale'), str(stale)],
                                capture_output=True, text=True)
        check(result.returncode != 0, 'the Release gate accepted pending work')

        variants = {
            'o3': ('-O3 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src', 'has no -O2 -g', True),
            'two-levels': ('-O1 -O2 -g -DNDEBUG -fdebug-prefix-map=/src=/aln/src', 'another optimization level', True),
            'nodebug': ('-O2 -DNDEBUG -fdebug-prefix-map=/src=/aln/src', 'has no -O2 -g', False),
            'unmapped': ('-O2 -g -DNDEBUG', 'debug-prefix-map', True),
        }
        for name, (flags, message, debug) in variants.items():
            build = make_build(fixture / name, 'Release', flags, run=True, debug=debug)
            result = subprocess.run(['bash', str(gate), str(fixture / name), str(build)],
                                    capture_output=True, text=True)
            check(result.returncode != 0 and message in result.stderr, f'the Release gate accepted the {name} variant')


def main() -> int:
    check_wiring()
    check_shell_gate()
    print(f'{checks} checks, {failures} failures')
    return 0 if failures == 0 else 1


if __name__ == '__main__':
    raise SystemExit(main())
