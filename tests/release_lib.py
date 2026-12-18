#!/usr/bin/env python3
"""Build the portable release as object files and a static library.

Only include/kt is staged as an include root. Every kernel source is compiled
with -c against that staged tree, then the objects are archived into
build/release/libkt.a. The staged public headers are kept beside the library so
the result can be inspected or consumed as a pair. The public headers require
the separate ktypes header, so its include directory is also on the compile
search path.
"""

from pathlib import Path
import os
import shlex
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "build" / "release"
INCLUDE_DIR = OUT_DIR / "include"
OBJ_DIR = OUT_DIR / "obj"
LIB_PATH = OUT_DIR / "libkt.a"
MANIFEST_PATH = OUT_DIR / "manifest.txt"

def ktypes_include() -> Path:
    raw = os.environ.get("KTYPES_INCLUDE")
    path = Path(raw) if raw else ROOT.parent / "ktypes" / "include"
    if not path.is_absolute():
        path = ROOT / path
    return path.resolve()


COMPILE_FLAGS = [
    "-std=gnu11",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-tree-loop-distribute-patterns",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-nostdinc",
    f"-I{ktypes_include()}",
]

MINIMAL_CONFIG = [
    "-DKT_CONFIG_SMP_CPUS=1",
    "-DKT_CONFIG_ENABLE_LOG=0",
    "-DKT_CONFIG_ENABLE_LATENCY=0",
]


def compiler() -> str:
    return os.environ.get("CC", "gcc")


def archiver() -> str:
    return os.environ.get("AR", "ar")


def release_defines() -> list[str]:
    raw = os.environ.get("KT_RELEASE_DEFINES")
    if raw is None:
        return list(MINIMAL_CONFIG)
    return shlex.split(raw)


def run(cmd: list[str], label: str) -> None:
    result = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    if result.returncode != 0:
        print(f"{label}: command failed:", " ".join(cmd), file=sys.stderr)
        if result.stdout:
            print(result.stdout, file=sys.stderr)
        if result.stderr:
            print(result.stderr, file=sys.stderr)
        raise SystemExit(1)


def build_library() -> tuple[list[Path], list[str]]:
    sources = sorted((ROOT / "kernel").rglob("*.c"))
    if not sources:
        print("release library: no kernel sources found", file=sys.stderr)
        raise SystemExit(1)

    # build/release is a derived directory; always rebuild it from scratch.
    shutil.rmtree(OUT_DIR, ignore_errors=True)
    INCLUDE_DIR.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ROOT / "include" / "kt", INCLUDE_DIR / "kt")

    defines = release_defines()
    include_flag = f"-I{INCLUDE_DIR}"
    objects: list[Path] = []

    for source in sources:
        obj = OBJ_DIR / source.relative_to(ROOT).with_suffix(".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        run(
            [
                compiler(),
                *COMPILE_FLAGS,
                *defines,
                include_flag,
                "-c",
                str(source),
                "-o",
                str(obj),
            ],
            "release library",
        )
        objects.append(obj)

    run(
        [archiver(), "rcs", str(LIB_PATH), *(str(obj) for obj in objects)],
        "release library",
    )

    MANIFEST_PATH.write_text(
        "kt release static library\n"
        f"compiler: {compiler()}\n"
        f"defines: {' '.join(defines) if defines else '(header defaults)'}\n"
        f"sources: {len(sources)}\n"
        f"objects: {len(objects)}\n"
        "archive: libkt.a\n"
        "headers: include/kt\n"
        "dependency: ktypes.h\n"
    )

    return sources, defines


def main() -> int:
    sources, defines = build_library()
    print(f"release library: OK ({len(sources)} objects -> {LIB_PATH.relative_to(ROOT)})")
    print(f"release config: {' '.join(defines) if defines else '(header defaults)'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
