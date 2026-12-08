#!/usr/bin/env python3
"""Verify that both isolated validation and its children leave no Python bytecode."""
from __future__ import annotations

import ast
import os
import runpy
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
isolated_temp_directory = runpy.run_path(str(ROOT / "tests" / "support" / "test_temp_dir.py"))["isolated_temp_directory"]
checks = 0
failures = 0


def check(condition: bool, message: str) -> None:
    global checks, failures
    checks += 1
    if not condition:
        failures += 1
        print(f"FAIL: {message}")


def isolated_run_writes_no_bytecode() -> None:
    with isolated_temp_directory(ROOT, "aln-python-bytecode") as root:
        (root / "helper_mod.py").write_text("VALUE = 7\n", encoding="utf-8")
        (root / "nested").mkdir()
        (root / "nested" / "other_mod.py").write_text("VALUE = 9\n", encoding="utf-8")
        (root / "main.py").write_text(
            "import subprocess\n"
            "import sys\n"
            "sys.path.insert(0, sys.argv[1])\n"
            "sys.path.insert(0, sys.argv[1] + '/nested')\n"
            "import helper_mod\n"
            "import other_mod\n"
            "subprocess.run([sys.executable, '-c', 'import child_mod'], "
            "cwd=sys.argv[1], check=True)\n"
            "print(helper_mod.VALUE + other_mod.VALUE)\n",
            encoding="utf-8",
        )
        (root / "child_mod.py").write_text("VALUE = 1\n", encoding="utf-8")
        environment = dict(os.environ)
        environment["PYTHONDONTWRITEBYTECODE"] = "1"
        result = subprocess.run(
            [sys.executable, "-I", "-B", str(root / "main.py"), str(root)],
            capture_output=True, text=True, env=environment,
        )
        check(result.returncode == 0, f"isolated run failed: {result.stderr.strip()}")
        check(result.stdout.strip() == "16", f"unexpected output: {result.stdout.strip()!r}")
        check(not list(root.rglob("*.pyc")), "a -B run wrote bytecode")
        check(not list(root.rglob("__pycache__")), "a -B run created __pycache__")


def local_modules_import_nothing_before_the_guard() -> None:
    folders = ("scripts", "tests", "tools")
    sources = [path for folder in folders for path in sorted((ROOT / folder).rglob("*.py"))]
    modules = {path.stem for path in sources}
    imported = set()
    importers = {}
    for path in sources:
        lines = []
        for node in ast.walk(ast.parse(path.read_text(encoding="utf-8"))):
            if isinstance(node, ast.Import):
                names = [alias.name for alias in node.names]
            elif isinstance(node, ast.ImportFrom):
                names = [node.module or ""]
            elif isinstance(node, ast.Attribute) and node.attr == "spec_from_file_location":
                lines.append(node.lineno)
                continue
            else:
                continue
            found = [name for name in names if name in modules]
            imported.update(found)
            lines += [node.lineno] if found else []
        if lines:
            importers[path] = min(lines)
    for path, first in importers.items():
        # A module only ever imported runs under the flag its importing script set.
        if path.stem in imported and "__main__" not in path.read_text(encoding="utf-8"):
            continue
        before = path.read_text(encoding="utf-8").splitlines()[: first - 1]
        check("sys.dont_write_bytecode = True" in before,
              f"{path.relative_to(ROOT).as_posix()}:{first} imports a repository module without disabling bytecode")
    check(len(importers) >= 16, f"only {len(importers)} importing scripts found")


def direct_run_writes_no_bytecode() -> None:
    with isolated_temp_directory(ROOT, "aln-python-direct") as root:
        shutil.copytree(ROOT / "scripts", root / "scripts", ignore=shutil.ignore_patterns("__pycache__"))
        environment = {key: value for key, value in os.environ.items() if not key.startswith("PYTHON")}
        for name in ("pkg_info.py", "prepare_game.py", "prepare_image.py", "game_report.py", "gen_import_names.py"):
            result = subprocess.run([sys.executable, str(root / "scripts" / name), "--help"],
                                    capture_output=True, text=True, env=environment, timeout=60)
            check(result.returncode == 0, f"{name} --help failed: {result.stderr.strip()[-200:]}")
        check(not list(root.rglob("__pycache__")), "a script run with no arguments or variables created __pycache__")


def every_isolated_invocation_disables_bytecode() -> None:
    powershell = sorted(path.relative_to(ROOT).as_posix() for path in (ROOT / "tools").rglob("*.ps1"))
    for name in powershell:
        text = (ROOT / name).read_text(encoding="utf-8")
        for number, line in enumerate(text.splitlines(), start=1):
            if "'-I'" in line:
                check("'-B'" in line, f"{name}:{number} runs Python isolated without -B")
    for name in ("tools/build.sh", "packaging/linux/test-deps.sh"):
        text = (ROOT / name).read_text(encoding="utf-8")
        for number, line in enumerate(text.splitlines(), start=1):
            if line.lstrip().startswith("#") or " -I" not in line:
                continue
            check(" -B" in line, f"{name}:{number} runs Python isolated without -B")


def prompt_check_exports_nothing() -> None:
    powershell = (ROOT / "tools/test.ps1").read_text(encoding="utf-8")
    lines = [line for line in powershell.splitlines() if "verify_prompts.py" in line and "Add-Suite" in line]
    check(len(lines) == 1 and "--no-export" in lines[0], "tools/test.ps1 still exports prompt images")
    shell = (ROOT / "tools/build.sh").read_text(encoding="utf-8")
    lines = [line for line in shell.splitlines() if "prompt_test" in line and "suite " in line]
    check(len(lines) == 1 and "--no-export" in lines[0], "tools/build.sh still exports prompt images")
    check("PYTHONDONTWRITEBYTECODE=1" in shell, "tools/build.sh does not stop child bytecode")
    check("PYTHONDONTWRITEBYTECODE = '1'" in powershell, "tools/test.ps1 does not stop child bytecode")


def main() -> int:
    isolated_run_writes_no_bytecode()
    local_modules_import_nothing_before_the_guard()
    direct_run_writes_no_bytecode()
    every_isolated_invocation_disables_bytecode()
    prompt_check_exports_nothing()
    print(f"{checks} checks, {failures} failures")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
