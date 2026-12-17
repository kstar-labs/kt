#!/usr/bin/env python3
"""Compile and link the generated single header in STB mode.

One translation unit defines KT_IMPLEMENTATION and includes the generated
build/single-header/kt.h. A second declaration-only TU includes the header
twice, and the minimal host stub is compiled against the same single header.
The combined objects are linked with -nostdlib so unresolved host references
cannot be hidden by libc.
"""

from __future__ import annotations

import sys
import tempfile
from pathlib import Path

from release_lib import COMPILE_FLAGS, ROOT, compiler, run

HEADER = ROOT / "build" / "single-header" / "kt.h"
STUB = ROOT / "tests" / "minimal_host_stub.c"
ENTRY = ROOT / "tests" / "link_entry.c"

CONFIGS = [
    (
        "minimal",
        [
            "-DKT_CONFIG_SMP_CPUS=1",
            "-DKT_CONFIG_ENABLE_LOG=0",
            "-DKT_CONFIG_ENABLE_LATENCY=0",
        ],
    ),
    (
        "services",
        [
            "-DKT_CONFIG_MAX_CPUS=4",
            "-DKT_CONFIG_SMP_CPUS=4",
            "-DKT_CONFIG_MAX_TASKS=4",
            "-DKT_CONFIG_TASK_STACK_SIZE=8192",
            "-DKT_CONFIG_ENABLE_LOG=1",
            "-DKT_CONFIG_ENABLE_LATENCY=1",
        ],
    ),
    (
        # The RISC-V mode macro is ignored on x86_64/AArch64; it lets the same
        # configuration also test a cross-compiled RISC-V single header.
        "builtin",
        [
            "-DKT_CONFIG_ENABLE_BUILTIN_CPU_PORT=1",
            "-DKT_CONFIG_RISCV_SMODE",
            "-DKT_CONFIG_ENABLE_LOG=0",
            "-DKT_CONFIG_ENABLE_LATENCY=0",
        ],
    ),
]


def main() -> int:
    if not HEADER.is_file():
        print(
            "single-header check: generated header is missing; "
            "run 'make single-header' first",
            file=sys.stderr,
        )
        return 1

    with tempfile.TemporaryDirectory(prefix="kt-single-header-") as tmp:
        tmp_path = Path(tmp)
        impl_source = tmp_path / "impl.c"
        impl_source.write_text('#define KT_IMPLEMENTATION\n#include "kt.h"\n')
        probe_source = tmp_path / "decl_probe.c"
        probe_source.write_text(
            '#include "kt.h"\n'
            '#include "kt.h"\n'
            "int kt_single_header_decl_probe(void)\n"
            "{\n"
            "    return (int)KT_CONFIG_SMP_CPUS;\n"
            "}\n"
        )

        include = f"-I{HEADER.parent}"
        for name, defines in CONFIGS:
            config_dir = tmp_path / name
            config_dir.mkdir()

            impl_object = config_dir / "impl.o"
            run(
                [
                    compiler(),
                    *COMPILE_FLAGS,
                    *defines,
                    include,
                    "-c",
                    str(impl_source),
                    "-o",
                    str(impl_object),
                ],
                "single-header check",
            )

            stub_object = config_dir / "stub.o"
            run(
                [
                    compiler(),
                    *COMPILE_FLAGS,
                    *defines,
                    "-DKT_SINGLE_HEADER",
                    include,
                    "-c",
                    str(STUB),
                    "-o",
                    str(stub_object),
                ],
                "single-header check",
            )

            probe_object = config_dir / "decl_probe.o"
            run(
                [
                    compiler(),
                    *COMPILE_FLAGS,
                    *defines,
                    include,
                    "-c",
                    str(probe_source),
                    "-o",
                    str(probe_object),
                ],
                "single-header check",
            )

            entry_object = config_dir / "link_entry.o"
            run(
                [
                    compiler(),
                    *COMPILE_FLAGS,
                    *defines,
                    include,
                    "-c",
                    str(ENTRY),
                    "-o",
                    str(entry_object),
                ],
                "single-header check",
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
                    str(config_dir / "check-link"),
                    str(impl_object),
                    str(stub_object),
                    str(probe_object),
                    str(entry_object),
                ],
                "single-header check",
            )

    print(
        f"single-header check: OK ({len(CONFIGS)} configs, "
        f"{HEADER.relative_to(ROOT)})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
