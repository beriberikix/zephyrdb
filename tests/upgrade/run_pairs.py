#!/usr/bin/env python3
# Copyright (c) 2026 ZephyrDB Contributors
# SPDX-License-Identifier: Apache-2.0
"""Check that storage written under one Zephyr release works under newer ones.

Takes a directory of tests/upgrade/storage images laid out as
<images>/<zephyr version>/<variant>/zephyr.exe. For every pair of versions, the
older image writes a flash file and the newer one verifies and keeps using it.
"""

import argparse
import itertools
import pathlib
import re
import subprocess
import sys
import tempfile

STEPS = ["test_1_write", "test_2_verify", "test_3_continue", "test_4_verify_continued"]


def version_key(name):
    match = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)", name)
    # Development branches such as "main" sort after every release.
    return tuple(map(int, match.groups())) if match else (float("inf"),)


def run_step(exe, flash, step):
    """Boot the image for one step; return (passed, output)."""
    try:
        result = subprocess.run(
            [str(exe), f"-flash={flash}", f"-test=upgrade::{step}"],
            capture_output=True, text=True, errors="replace", timeout=60,
            cwd=flash.parent,
        )
    except subprocess.TimeoutExpired as err:
        return False, f"timed out\n{err.stdout or ''}"
    output = result.stdout + result.stderr
    # A mistyped or missing test would also exit 0, so look for its result.
    passed = result.returncode == 0 and f"PASS - {step} " in output
    return passed, output


def run_pair(old, new, old_version, new_version):
    """Return None on success, or a description of the failure."""
    with tempfile.TemporaryDirectory() as tmp:
        flash = pathlib.Path(tmp) / "flash.bin"
        for step in STEPS:
            exe = old if step == STEPS[0] else new
            passed, output = run_step(exe, flash, step)
            if not passed:
                return f"{step} failed\n{output}"
            if step == "test_2_verify":
                # Prove that the two images really are different releases.
                want = [v[1:] if v.startswith("v") else None
                        for v in (old_version, new_version)]
                found = re.search(r"written by Zephyr (\S+), read by Zephyr (\S+)", output)
                if not found or any(w and w != f for w, f in zip(want, found.groups())):
                    return f"unexpected Zephyr versions\n{output}"
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("images", type=pathlib.Path)
    images = parser.parse_args().images.resolve()

    versions = sorted((p.name for p in images.iterdir() if p.is_dir()), key=version_key)
    variants = sorted({p.parent.name for p in images.glob("*/*/zephyr.exe")})
    if len(versions) < 2 or not variants:
        sys.exit(f"need images for at least two Zephyr versions, found {versions}")

    failures = 0
    for variant in variants:
        for old, new in itertools.combinations(versions, 2):
            exes = [images / v / variant / "zephyr.exe" for v in (old, new)]
            for exe in exes:
                if not exe.is_file():
                    sys.exit(f"missing image: {exe}")
                exe.chmod(0o755)
            error = run_pair(*exes, old, new)
            print(f"{'FAIL' if error else 'PASS'}  {variant}: {old} -> {new}", flush=True)
            if error:
                failures += 1
                print(error, flush=True)
    if failures:
        sys.exit(f"{failures} upgrade(s) failed")


if __name__ == "__main__":
    main()
