#!/usr/bin/env python3
"""Run NativeMetal's ObjC++ host tests one by one and compare them with an older commit (macOS only).

tools/run_objc_tests.py runs all tests in one process, and the first failing assert() hides the rest. Upstream skips that job on its
pull requests, so tests that no longer match the driver stay unnoticed. Here every test has its own process, and only a test that
passes at the base and fails at the new commit, or that is new and fails, is an error. Some tests depend on which IDs and addresses
macOS gives to surfaces, so such a test runs again at both commits; it is no error when it fails at the base as well.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

TESTS = 'objc/NativeAdrenoMetalV2/tests/nmv2_objc_runtime_test.mm'
REPEATS = 10


def test_names(source: str) -> list[str]:
    """The tests of main() that the build without the AIR compiler contains."""
    names, skipping = [], False
    for line in source[source.index('\nint main('):].split('\n'):
        if line.startswith('#if !defined(NM_V2_NO_AIR_COMPILER)'):
            skipping = True
        elif line.startswith('#endif'):
            skipping = False
        match = re.match(r'\s*NMV2_RUN_TEST\((\w+)', line)
        if match and not skipping:
            names.append(match[1])
    return names


def build(repo: Path, out: Path) -> Path:
    """The test program: run_objc_tests.py builds it, and its last command, the program itself, is kept instead of run."""
    spec = importlib.util.spec_from_file_location('run_objc_tests', repo / 'tools/run_objc_tests.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    real, kept = module.run, []

    def run(command, **kwargs):
        if len(command) == 1:
            kept.append(shutil.copy2(command[0], out))
        else:
            real(command, **kwargs)
    module.run = run
    sys.argv = ['run_objc_tests.py']
    module.main()
    if len(kept) != 1:
        raise SystemExit(f'{repo}: no test program')
    return Path(kept[0])


def results(program: Path, names: list[str]) -> dict[str, str]:
    """'' for a test that passed, otherwise why it failed."""
    out = {}
    for name in names:
        try:
            done = subprocess.run([str(program)], env={**os.environ, 'NMV2_OBJC_TEST_FILTER': name}, text=True, errors='replace',
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        except subprocess.TimeoutExpired:
            out[name] = 'no end after 120 s'
            continue
        lines = [l for l in done.stdout.split('\n') if 'Assertion failed' in l] or done.stdout.strip().split('\n')[-1:]
        out[name] = '' if done.returncode == 0 else f'exit {done.returncode}: {lines[0][:300]}'
    return out


def compare(new: dict[str, str], base: dict[str, str]) -> list[str]:
    worse = []
    for name, why in new.items():
        before = 'new' if name not in base else 'failed' if base[name] else 'passed'
        print(f"{'FAIL' if why else 'PASS'} {name} (base: {before}){' ' + why if why else ''}")
        if why and before != 'failed':
            worse.append(name)
    return worse


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--new', type=Path, required=True)
    parser.add_argument('--base', type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        found = []
        for which, repo in (('new', args.new.resolve()), ('base', args.base.resolve())):
            program = build(repo, Path(tmp) / which)
            found.append(results(program, test_names((repo / TESTS).read_text())))
        worse = compare(*found)
        for name in [w for w in worse if w in found[1]]:
            counts = [sum(1 for _ in range(REPEATS) if results(Path(tmp) / which, [name])[name]) for which in ('new', 'base')]
            print(f'AGAIN {name}: {counts[0]} of {REPEATS} runs failed, {counts[1]} of {REPEATS} at the base')
            if counts[1]:
                worse.remove(name)
    print(f'{len(found[0])} tests, {sum(1 for w in found[0].values() if w)} failed, {len(worse)} of them not at the base')
    return 1 if worse else 0


if __name__ == '__main__':
    raise SystemExit(main())
