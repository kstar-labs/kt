#!/usr/bin/env python3
"""Ensure the scheduler core does not include architecture/host interfaces."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent

# Portable module headers. include/cpu.h is the x86_64 host-compatibility
# wrapper and is intentionally excluded from this scan.
MODULE_HEADERS = [
    "include/atomic.h",
    "include/hrtimer.h",
    "include/kernel_cpu.h",
    "include/kernel_port.h",
    "include/latency.h",
    "include/list.h",
    "include/mutex.h",
    "include/panic.h",
    "include/preempt.h",
    "include/rt_mutex.h",
    "include/sched.h",
    "include/sched_class.h",
    "include/sched_prio.h",
    "include/spinlock.h",
    "include/task.h",
    "include/task_ext.h",
    "include/time.h",
    "include/time_port.h",
    "include/timer.h",
    "include/types.h",
    "include/waitqueue.h",
]

# The core may only use its port interface, never these direct host/arch
# includes or entry points.
INCLUDE_RE = re.compile(
    r'#\s*include\s*[<"](?:arch(?:/|\.h[">])|barrier\.h[">]|cpu\.h[">]|'
    r'trap\.h[">]|lapic\.h[">])'
)
CALL_RE = re.compile(
    r'\b(?:arch_irq_save|arch_irq_restore|arch_irq_enable|arch_irq_enabled|'
    r'arch_irq_flags_enabled|arch_context_switch|arch_task_init_context|'
    r'arch_cpu_relax|this_cpu|in_irq_context|lapic_send_ipi)\s*\('
)
ASM_RE = re.compile(r'\b(?:__asm__|asm)\b')


def scan() -> int:
    files = sorted((ROOT / "kernel").rglob("*.[ch]"))
    files += sorted((ROOT / "time").rglob("*.[ch]"))
    files += [ROOT / path for path in MODULE_HEADERS]
    failures = 0

    for path in files:
        text = path.read_text()
        for line_no, line in enumerate(text.splitlines(), 1):
            if INCLUDE_RE.search(line):
                print(f"{path.relative_to(ROOT)}:{line_no}: forbidden host/arch include: {line.strip()}")
                failures += 1
            if CALL_RE.search(line):
                print(f"{path.relative_to(ROOT)}:{line_no}: forbidden host/arch call: {line.strip()}")
                failures += 1
            if ASM_RE.search(line):
                print(f"{path.relative_to(ROOT)}:{line_no}: direct assembly in core: {line.strip()}")
                failures += 1

    if failures:
        print(f"module boundary check: FAILED ({failures} violation(s))")
        return 1
    print(f"module boundary check: OK ({len(files)} files scanned)")
    return 0


if __name__ == "__main__":
    sys.exit(scan())
