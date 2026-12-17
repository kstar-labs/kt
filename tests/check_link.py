#!/usr/bin/env python3
"""Link kt's static release library against a minimal link-only host stub.

The library is built by `make release-lib`. This check compiles the stub with
the same configuration and staged headers, then links it together with every
object in libkt.a (--whole-archive). The result is linked with -nostdlib so a
missing mandatory host/port dependency cannot be hidden by libc.
"""

import sys

from release_lib import (
    COMPILE_FLAGS,
    INCLUDE_DIR,
    LIB_PATH,
    OUT_DIR,
    ROOT,
    compiler,
    release_defines,
    run,
)

STUB_SOURCE = ROOT / "tests" / "minimal_host_stub.c"
ENTRY_SOURCE = ROOT / "tests" / "link_entry.c"
STUB_OBJECT = OUT_DIR / "minimal_host_stub.o"
ENTRY_OBJECT = OUT_DIR / "link_entry.o"
LINK_BINARY = OUT_DIR / "check-link"


def main() -> int:
    if not LIB_PATH.is_file() or not INCLUDE_DIR.is_dir():
        print(
            "link check: build/release/libkt.a is missing; run 'make release-lib' first",
            file=sys.stderr,
        )
        return 1

    defines = release_defines()
    include_flag = f"-I{INCLUDE_DIR}"

    for source, obj in (
        (STUB_SOURCE, STUB_OBJECT),
        (ENTRY_SOURCE, ENTRY_OBJECT),
    ):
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
            "link check",
        )

    run(
        [
            compiler(),
            "-nostdlib",
            "-nostartfiles",
            "-nodefaultlibs",
            "-no-pie",
            "-Wl,-e,kt_link_entry",
            "-o",
            str(LINK_BINARY),
            str(STUB_OBJECT),
            str(ENTRY_OBJECT),
            "-Wl,--whole-archive",
            str(LIB_PATH),
            "-Wl,--no-whole-archive",
        ],
        "link check",
    )

    print(
        "link check: OK "
        f"({LIB_PATH.relative_to(ROOT)} + minimal host stub -> "
        f"{LINK_BINARY.relative_to(ROOT)})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
