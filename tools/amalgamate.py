#!/usr/bin/env python3
"""Generate the STB-style single-header distribution of kt.

Source of truth remains include/kt/ + kernel/. This tool concatenates the
public headers, private internal headers and kernel sources into one file
guarded by KT_IMPLEMENTATION. It rejects any include that is not part of the
module so the generated file stays self-contained.
"""

from __future__ import annotations

import argparse
import heapq
import re
import sys
from pathlib import Path
from typing import Optional

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUTPUT = ROOT / "build" / "single-header" / "kt.h"

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+([<"])([^>"]+)[>"]')
ANY_INCLUDE_RE = re.compile(r"^\s*#\s*include\b")
OUTER_GUARD = "KT_SINGLE_HEADER_H"
EXTERNAL_INCLUDES = {"ktypes.h"}


class AmalgamateError(Exception):
    pass


def rel(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def collect_inputs() -> tuple[list[Path], list[Path], list[Path]]:
    public_headers = sorted((ROOT / "include" / "kt").glob("*.h"))
    internal_headers = sorted((ROOT / "kernel").rglob("*.h"))
    sources = sorted((ROOT / "kernel").rglob("*.c"))
    if not public_headers or not sources:
        raise AmalgamateError("no include/kt headers or kernel sources found")
    return public_headers, internal_headers, sources


def resolve_include(
    current: Path,
    target: str,
    delimiter: str,
    headers: set[Path],
) -> Optional[Path]:
    if target in EXTERNAL_INCLUDES:
        if delimiter != '"':
            raise AmalgamateError(
                f"{rel(current)}: external dependency must use quotes: {target!r}"
            )
        return None
    if delimiter != '"':
        raise AmalgamateError(
            f"{rel(current)}: non-local include <{target}> is not allowed"
        )
    if target.startswith("kt/"):
        candidate = ROOT / "include" / target
    else:
        candidate = current.parent / target
    candidate = candidate.resolve()
    if candidate not in headers:
        raise AmalgamateError(
            f"{rel(current)}: include {target!r} is not part of include/kt + kernel"
        )
    return candidate


def parse_includes(path: Path, headers: set[Path]) -> list[Path]:
    dependencies: list[Path] = []
    for line_no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        match = INCLUDE_RE.match(line)
        if match:
            dependency = resolve_include(
                path, match.group(2), match.group(1), headers
            )
            if dependency is not None:
                dependencies.append(dependency)
        elif ANY_INCLUDE_RE.match(line):
            raise AmalgamateError(f"{rel(path)}:{line_no}: unsupported include form")
    return dependencies


def topo_sort(files: list[Path], dependencies: dict[Path, list[Path]]) -> list[Path]:
    ordering = {rel(path): path for path in files}
    indegree = {name: 0 for name in ordering}
    dependents: dict[str, list[str]] = {name: [] for name in ordering}

    for path in files:
        name = rel(path)
        for dependency in sorted(set(dependencies.get(path, []))):
            dep_name = rel(dependency)
            if dep_name not in ordering:
                continue
            dependents[dep_name].append(name)
            indegree[name] += 1

    ready = [name for name, degree in indegree.items() if degree == 0]
    heapq.heapify(ready)
    result: list[Path] = []

    while ready:
        name = heapq.heappop(ready)
        result.append(ordering[name])
        for dependent in sorted(dependents[name]):
            indegree[dependent] -= 1
            if indegree[dependent] == 0:
                heapq.heappush(ready, dependent)

    if len(result) != len(files):
        cycle = ", ".join(sorted(name for name, degree in indegree.items() if degree))
        raise AmalgamateError(f"include dependency cycle among: {cycle}")

    return result


def strip_includes(path: Path) -> str:
    lines: list[str] = []
    for line_no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        match = INCLUDE_RE.match(line)
        if match:
            delimiter, target = match.group(1), match.group(2)
            if target in EXTERNAL_INCLUDES and delimiter == '"':
                lines.append(line)
                continue
            if target in EXTERNAL_INCLUDES:
                raise AmalgamateError(
                    f"{rel(path)}:{line_no}: external dependency must use quotes"
                )
            continue
        if ANY_INCLUDE_RE.match(line):
            raise AmalgamateError(f"{rel(path)}:{line_no}: unsupported include form")
        lines.append(line)
    return "\n".join(lines).rstrip() + "\n"


def section(title: str, path: Path) -> str:
    return (
        "\n"
        "/* ============================================================================\n"
        f" * {title}: {rel(path)}\n"
        " * ========================================================================== */\n"
    )


def file_version() -> str:
    text = (ROOT / "include" / "kt" / "version.h").read_text(encoding="utf-8")
    match = re.search(r'#\s*define\s+KT_VERSION_STRING\s+"([^"]+)"', text)
    return match.group(1) if match else "unknown"


def preamble(public_count: int, source_count: int) -> str:
    license_text = (ROOT / "LICENSE").read_text(encoding="utf-8").rstrip()
    lines = [
        "/*",
        f" * kt single-header distribution, version {file_version()}",
        " *",
        " * Generated by tools/amalgamate.py from include/kt/ + kernel/.",
        " * Do not edit this file directly; edit the modular sources and run",
        " * `make single-header`.",
        " *",
        " * STB-style usage:",
        " *   In exactly one C translation unit:",
        " *     #define KT_IMPLEMENTATION",
        " *     #include \"kt.h\"",
        " *   In every other translation unit:",
        " *     #include \"kt.h\"",
        " *",
        " * This header depends on ktypes.h for its base types; include the",
        " * ktypes include directory on the compiler search path.",
        " *",
        " * The host provides the remaining kt_port_* / kt_port_time_* functions,",
        " * kt_host_panic(), and optional host services selected by KT_CONFIG_ENABLE_*.",
        " * KT_CONFIG_ENABLE_BUILTIN_CPU_PORT may supply the local IRQ/relax primitives.",
        " * All translation units must use identical KT_CONFIG_* definitions.",
        " *",
        " * License:",
        " *",
    ]
    for license_line in license_text.splitlines():
        if license_line:
            lines.append(" * " + license_line.replace("*/", "* /"))
        else:
            lines.append(" *")
    lines.append(" */")
    lines.append(f"#ifndef {OUTER_GUARD}")
    lines.append(f"#define {OUTER_GUARD}")
    lines.append("")
    lines.append(f"/* Merged {public_count} public headers and {source_count} kernel sources. */")
    return "\n".join(lines)


def generate() -> tuple[str, int, int, int]:
    public_headers, internal_headers, sources = collect_inputs()
    headers = set(public_headers + internal_headers)

    dependencies: dict[Path, list[Path]] = {}
    for path in public_headers + internal_headers:
        dependencies[path] = parse_includes(path, headers)
    for path in sources:
        parse_includes(path, headers)

    public_set = set(public_headers)
    internal_set = set(internal_headers)
    for path in public_headers:
        for dependency in dependencies[path]:
            if dependency not in public_set:
                raise AmalgamateError(
                    f"{rel(path)}: public header may not depend on private header "
                    f"{rel(dependency)}"
                )
    for path in internal_headers:
        for dependency in dependencies[path]:
            if dependency not in public_set and dependency not in internal_set:
                raise AmalgamateError(
                    f"{rel(path)}: internal header depends on non-module file "
                    f"{rel(dependency)}"
                )

    public_order = topo_sort(public_headers, dependencies)
    internal_order = topo_sort(internal_headers, dependencies)

    parts = [preamble(len(public_order), len(sources))]
    for path in public_order:
        parts.append(section("public declarations", path))
        parts.append(strip_includes(path))

    parts.append("\n#ifdef KT_IMPLEMENTATION\n")
    parts.append("/* Implementation section: only compiled in one translation unit. */\n")
    for path in internal_order:
        parts.append(section("implementation helper", path))
        parts.append(strip_includes(path))
    for path in sources:
        parts.append(section("implementation source", path))
        parts.append(strip_includes(path))
    parts.append("\n#endif /* KT_IMPLEMENTATION */\n")
    parts.append(f"#endif /* {OUTER_GUARD} */\n")

    text = "\n".join(parts)
    for line in text.splitlines():
        if not ANY_INCLUDE_RE.match(line):
            continue
        match = INCLUDE_RE.match(line)
        if (match is None or match.group(1) != '"' or
                match.group(2) not in EXTERNAL_INCLUDES):
            raise AmalgamateError(
                "generated header still contains an unexpected active #include"
            )
    return text, len(public_order), len(internal_order), len(sources)


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output",
        type=Path,
        default=DEFAULT_OUTPUT,
        help=f"output path (default: {DEFAULT_OUTPUT.relative_to(ROOT)})",
    )
    args = parser.parse_args(argv)
    output = args.output
    try:
        text, public_count, internal_count, source_count = generate()
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(text, encoding="utf-8")
    except (AmalgamateError, OSError) as error:
        print(f"single header: FAILED: {error}", file=sys.stderr)
        return 1

    try:
        shown = output.resolve().relative_to(ROOT)
    except ValueError:
        shown = output
    print(
        f"single header: OK ({public_count} public headers, "
        f"{internal_count} private headers, {source_count} sources -> {shown})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
