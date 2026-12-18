#!/usr/bin/env python3
"""Compile the portable release with its own headers and ktypes.

The test stages the public headers in a temporary include directory so the
normal host include tree is never visible. It also builds each public header
standalone. Optional logging/latency host services are disabled to verify that
the minimal host interface is sufficient.
"""

from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
CC = os.environ.get("CC", "gcc")

from release_lib import ktypes_include

BASE_FLAGS = [
    "-std=gnu11",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-ffreestanding",
    "-fno-builtin",
    "-nostdinc",
    "-fsyntax-only",
]

MINIMAL_CONFIG = [
    "-DKT_CONFIG_SMP_CPUS=1",
    "-DKT_CONFIG_ENABLE_LOG=0",
    "-DKT_CONFIG_ENABLE_LATENCY=0",
]

ALTERNATE_CONFIG = [
    "-DKT_CONFIG_MAX_CPUS=4",
    "-DKT_CONFIG_SMP_CPUS=4",
    "-DKT_CONFIG_MAX_TASKS=4",
    "-DKT_CONFIG_TASK_STACK_SIZE=8192",
    "-DKT_CONFIG_ENABLE_LOG=1",
    "-DKT_CONFIG_ENABLE_LATENCY=1",
]


def run(cmd: list[str]) -> None:
    result = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    if result.returncode != 0:
        print("release check: command failed:", " ".join(cmd), file=sys.stderr)
        if result.stdout:
            print(result.stdout, file=sys.stderr)
        if result.stderr:
            print(result.stderr, file=sys.stderr)
        raise SystemExit(1)


def main() -> int:
    sources = sorted((ROOT / "kernel").rglob("*.c"))
    headers = sorted((ROOT / "include" / "kt").glob("*.h"))

    with tempfile.TemporaryDirectory(prefix="kt-release-") as tmp:
        tmp_path = Path(tmp)
        staged_include = tmp_path / "include"
        shutil.copytree(ROOT / "include" / "kt", staged_include / "kt")

        include = [f"-I{staged_include}", f"-I{ktypes_include()}"]

        for source in sources:
            run([CC, *BASE_FLAGS, *MINIMAL_CONFIG, *include, str(source)])

        for header in headers:
            probe = tmp_path / f"header_{header.stem}.c"
            probe.write_text(f'#include "kt/{header.name}"\n')
            run([CC, *BASE_FLAGS, *MINIMAL_CONFIG, *include, str(probe)])

        # Also exercise non-default capacity and optional-service settings.
        for source in sources:
            run([CC, *BASE_FLAGS, *ALTERNATE_CONFIG, *include, str(source)])

    print(f"release check: OK ({len(sources)} sources, {len(headers)} headers)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
