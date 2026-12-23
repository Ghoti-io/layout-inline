#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Layout Inline.
#
# Ghoti.io Layout Inline is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Build mutants of the layout sources in a tree of their own.

A mutation check runs beside other targets of the same make, and beside other mutation checks. It never writes to the
sources, the objects or the library those use: Mutants copies the tree under build/, with its finished objects, so that
only the mutated file is compiled again, and removes the copy at the end.
"""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from layout_sources import source_with

ROOT = Path(__file__).resolve().parents[2]
PREFIX = os.environ.get("PREFIX", str(ROOT.parents[1] / ".local"))
BUILD = os.environ.get("BUILD", "linux/release")   # as the Makefile has it, with the system in front
if "/" not in BUILD:
    BUILD = f"linux/{BUILD}"
COPIED = ("src", "include", "examples", "tests")   # what the Makefile searches with find, which follows no link
LINKED = ("data", "fuzz")   # of tests/
FLAGS = Path("build") / BUILD / "objects/.flags"   # what the objects were compiled with


class MutantError(Exception):
    """A mutant that was not rejected, or a check that could not be made."""


class Mutants:
    """`with Mutants("l1") as mutants:` a copy of the tree; mutants.rejects() makes one mutant of it."""

    def __init__(self, name: str):
        self.name = name

    def __enter__(self) -> Mutants:
        objects = Path("build") / BUILD / "objects"
        (ROOT / "build" / BUILD).mkdir(parents=True, exist_ok=True)
        self.tree = Path(tempfile.mkdtemp(prefix=f"mutants-{self.name}-", dir=ROOT / "build" / BUILD))
        try:
            shutil.copy2(ROOT / "Makefile", self.tree)
            for name in COPIED:
                shutil.copytree(ROOT / name, self.tree / name,
                                ignore=lambda at, names: [n for n in names if Path(at) == ROOT / "tests" and n in LINKED])
            for name in LINKED:
                (self.tree / "tests" / name).symlink_to(ROOT / "tests" / name)
            (self.tree / "tools").symlink_to(ROOT / "tools")
            # With their times, so that make finds them current. A test's object may be half written: another target's.
            shutil.copytree(ROOT / "build" / BUILD / "generated", self.tree / "build" / BUILD / "generated")
            shutil.copytree(ROOT / objects, self.tree / objects, ignore=shutil.ignore_patterns("tests"))
            (self.tree / objects / "tests").mkdir()
            self.flags = (self.tree / FLAGS).read_text()
        except BaseException:
            shutil.rmtree(self.tree, ignore_errors=True)
            raise
        return self

    def __exit__(self, *_: object) -> None:
        shutil.rmtree(self.tree, ignore_errors=True)

    def _test(self, app: str, test: str) -> subprocess.CompletedProcess[str]:
        """Build the test program `app` in the copy and run one test of it."""
        name = "test_" + app.removeprefix("test")[0].lower() + app.removeprefix("test")[1:]
        for end in (".o", ".d"):
            at = Path("build") / BUILD / "objects/tests" / (name + end)
            if not (self.tree / at).exists():
                shutil.copy2(ROOT / at, self.tree / at)   # finished: the program is a prerequisite of the check
        program = Path("build") / BUILD / "apps" / app
        # TEST_DATA is an absolute path in the flags: the copy's own would have every object compiled again.
        built = subprocess.run(["make", f"PREFIX={PREFIX}", f"BUILD={BUILD.split('/', 1)[1]}", f"TEST_DATA={ROOT}/tests/data", str(program)],
                               cwd=self.tree, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if (self.tree / FLAGS).read_text() != self.flags:
            raise MutantError(f"the flags of the copy are not those its objects were compiled with:\n{(self.tree / FLAGS).read_text()}")
        if built.returncode:
            raise MutantError(f"{app} does not build (exit {built.returncode}):\n{built.stdout[-4000:]}")
        ran = subprocess.run([str(self.tree / program), f"--gtest_filter={test}", "--gtest_brief=1"], cwd=self.tree, text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             env={**os.environ, "LD_LIBRARY_PATH": f"{PREFIX}/lib/ghoti.io:{PREFIX}/lib"})
        if "1 test from 1 test suite ran" not in ran.stdout:
            raise MutantError(f"{test} did not run (exit {ran.returncode}):\n{ran.stdout[-4000:]}")
        return ran

    def rejects(self, needle: str, replacement: str, app: str, test: str, says: str = "") -> None:
        """Put `replacement` for `needle`, which one source file holds once: `test` of the program `app` passes before and fails
        after, in an expectation that has `says` in it. The copy is as it was afterwards."""
        source = source_with(self.tree, needle)
        original = source.read_text()
        control = self._test(app, test)
        if control.returncode:
            raise MutantError(f"{test} fails without the mutant:\n{control.stdout[-4000:]}")
        try:
            source.write_text(original.replace(needle, replacement))
            ran = self._test(app, test)
        finally:
            source.write_text(original)
        if ran.returncode == 0 or f"[  FAILED  ] {test}" not in ran.stdout or says not in ran.stdout:
            raise MutantError(f"{test} does not reject the mutant of {source.name} (exit {ran.returncode}):\n{ran.stdout[-4000:]}")


def check(name: str, mutants: tuple[tuple[str, ...], ...], done: str) -> int:
    """Every one of `mutants`, the arguments of Mutants.rejects(), is rejected: 0, and `done` is said. 1 where one is not."""
    try:
        with Mutants(name) as tree:
            for mutant in mutants:
                tree.rejects(*mutant)
    except (OSError, RuntimeError, MutantError, shutil.Error) as error:
        print(f"layout_{name}_mutation_check: {error}", file=sys.stderr)
        return 1
    print(f"layout_{name}_mutation_check: {done}")
    return 0
