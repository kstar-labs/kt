#!/usr/bin/env python3
"""Ensure the portable runtime does not include architecture/host interfaces.

The optional built-in CPU port is the only place allowed to contain inline
assembly; its architecture selection is explicit and opt-in.
"""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent

# Portable module headers. Host-side include/cpu.h, panic.h, latency.h and
# console.h are intentionally excluded from this scan.
MODULE_HEADERS = [
    "include/kt/atomic.h",
    "include/kt/config.h",
    "include/kt/cpu_port.h",
    "include/kt/host.h",
    "include/kt/hrtimer.h",
    "include/kt/kernel_cpu.h",
    "include/kt/kernel_port.h",
    "include/kt/list.h",
    "include/kt/mutex.h",
    "include/kt/preempt.h",
    "include/kt/rt_mutex.h",
    "include/kt/sched.h",
    "include/kt/sched_class.h",
    "include/kt/sched_prio.h",
    "include/kt/spinlock.h",
    "include/kt/task.h",
    "include/kt/task_ext.h",
    "include/kt/time.h",
    "include/kt/time_port.h",
    "include/kt/timer.h",
    "include/kt/types.h",
    "include/kt/version.h",
    "include/kt/kt.h",
    "include/kt/waitqueue.h",
]

# The core may only use its port interface, never these direct host/arch
# includes or entry points.
INCLUDE_RE = re.compile(
    r'#\s*include\s*[<"](?:arch(?:/|\.h[">])|barrier\.h[">]|cpu\.h[">]|'
    r'panic\.h[">]|console\.h[">]|latency\.h[">]|trap\.h[">]|lapic\.h[">])'
)
CALL_RE = re.compile(
    r'\b(?:arch_irq_save|arch_irq_restore|arch_irq_enable|arch_irq_enabled|'
    r'arch_irq_flags_enabled|arch_context_switch|arch_task_init_context|'
    r'arch_cpu_relax|this_cpu|in_irq_context|lapic_send_ipi)\s*\('
)
ASM_RE = re.compile(r'\b(?:__asm__|asm)\b')
ASM_ALLOWED = {"include/kt/cpu_port.h"}


def scan() -> int:
    files = sorted((ROOT / "kernel").rglob("*.[ch]"))
    files += [ROOT / path for path in MODULE_HEADERS]
    failures = 0

    for path in files:
        text = path.read_text()
        relative = path.relative_to(ROOT).as_posix()
        for line_no, line in enumerate(text.splitlines(), 1):
            if INCLUDE_RE.search(line):
                print(f"{path.relative_to(ROOT)}:{line_no}: forbidden host/arch include: {line.strip()}")
                failures += 1
            if CALL_RE.search(line):
                print(f"{path.relative_to(ROOT)}:{line_no}: forbidden host/arch call: {line.strip()}")
                failures += 1
            if ASM_RE.search(line) and relative not in ASM_ALLOWED:
                print(f"{path.relative_to(ROOT)}:{line_no}: direct assembly in core: {line.strip()}")
                failures += 1

    if failures:
        print(f"module boundary check: FAILED ({failures} violation(s))")
        return 1
    print(f"module boundary check: OK ({len(files)} files scanned)")
    return 0


if __name__ == "__main__":
    sys.exit(scan())
